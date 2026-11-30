#include "download.hpp"
#include "curl_init.hpp"
#include "remote_archive.hpp"
#include "app/curl_https.hpp"
#include "paths.hpp"

#include <curl/curl.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <unistd.h>

extern "C" {
#include "core/util.h"
}

namespace pipensx::bg {
namespace {

struct TransferContext {
    FILE* file = nullptr;
    Status* status = nullptr;
    std::string partPath;
    uint64_t startOffset = 0;
    uint64_t written = 0;
    uint64_t lastStatusMs = 0;
    uint64_t lastSpeedMs = 0;
    uint64_t lastSpeedBytes = 0;
    uint64_t reportedTotal = 0;
    long httpCode = 0;
    curl_off_t contentLength = -1;
    curl_off_t rangeTotal = -1;
    bool restart = false;
    std::string error;
};

void updateStatus(TransferContext& ctx, uint64_t now) {
    if (!ctx.status)
        return;
    const uint64_t downloaded = ctx.startOffset + ctx.written;
    ctx.status->state = "downloading";
    ctx.status->downloaded = downloaded;
    if (ctx.reportedTotal)
        ctx.status->total = ctx.reportedTotal;
    if (ctx.lastSpeedMs && now > ctx.lastSpeedMs) {
        const uint64_t delta = downloaded >= ctx.lastSpeedBytes
                                   ? downloaded - ctx.lastSpeedBytes
                                   : 0;
        ctx.status->speedBytesPerSecond =
            delta * 1000ULL / (now - ctx.lastSpeedMs);
    }
    ctx.lastSpeedMs = now;
    ctx.lastSpeedBytes = downloaded;
    writeStatus(*ctx.status);
}

void resolveTotal(TransferContext& ctx) {
    if (ctx.httpCode == 206) {
        ctx.reportedTotal =
            ctx.rangeTotal > 0
                ? static_cast<uint64_t>(ctx.rangeTotal)
                : (ctx.contentLength > 0
                       ? ctx.startOffset +
                             static_cast<uint64_t>(ctx.contentLength)
                       : 0);
    } else if (ctx.httpCode == 200) {
        // A 200 on a resumed request means the server ignored Range. The
        // write callback truncates on its first chunk and starts over.
        ctx.reportedTotal =
            ctx.contentLength > 0 ? static_cast<uint64_t>(ctx.contentLength) : 0;
    } else {
        ctx.reportedTotal = 0;
    }
}

size_t headerCallback(char* data, size_t size, size_t count, void* userdata) {
    auto& ctx = *static_cast<TransferContext*>(userdata);
    const size_t length = size * count;
    std::string line(data, length);
    if (line.compare(0, 5, "HTTP/") == 0) {
        const size_t space = line.find(' ');
        if (space != std::string::npos)
            ctx.httpCode = std::strtol(line.c_str() + space + 1, nullptr, 10);
        ctx.contentLength = -1;
        ctx.rangeTotal = -1;
        // A 200 on a resumed request means the server ignored Range.
        if (ctx.httpCode == 200 && ctx.startOffset > 0)
            ctx.restart = true;
        return length;
    }

    std::string lower;
    lower.reserve(line.size());
    for (unsigned char c : line)
        lower.push_back(static_cast<char>(std::tolower(c)));

    const std::string lengthKey = "content-length:";
    if (lower.compare(0, lengthKey.size(), lengthKey) == 0) {
        ctx.contentLength = std::strtoll(
            line.c_str() + lengthKey.size(), nullptr, 10);
        return length;
    }

    const std::string rangeKey = "content-range:";
    if (lower.compare(0, rangeKey.size(), rangeKey) == 0) {
        const size_t slash = line.find('/');
        if (slash != std::string::npos)
            ctx.rangeTotal = std::strtoll(line.c_str() + slash + 1, nullptr, 10);
        return length;
    }
    return length;
}

size_t writeCallback(char* data, size_t size, size_t count, void* userdata) {
    auto& ctx = *static_cast<TransferContext*>(userdata);
    const size_t length = size * count;
    if (!ctx.file)
        return 0;

    if (ctx.restart) {
        std::fflush(ctx.file);
        if (ftruncate(fileno(ctx.file), 0) != 0) {
            ctx.error = "Unable to truncate the partial download.";
            return 0;
        }
        std::fseek(ctx.file, 0, SEEK_SET);
        ctx.written = 0;
        ctx.startOffset = 0;
        ctx.restart = false;
        ctx.reportedTotal = 0;
    }

    if (ctx.reportedTotal == 0)
        resolveTotal(ctx);

    const size_t written = std::fwrite(data, 1, length, ctx.file);
    if (written != length) {
        ctx.error = "Unable to write the downloaded package.";
        return 0;
    }
    ctx.written += written;

    const uint64_t now = now_ms();
    if (ctx.lastStatusMs == 0 || now - ctx.lastStatusMs >= 1000)
        updateStatus(ctx, now);
    return length;
}

uint64_t fileSize(const std::string& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input)
        return 0;
    const std::streamoff size = input.tellg();
    return size > 0 ? static_cast<uint64_t>(size) : 0;
}

struct RangeContext {
    const std::function<bool(const uint8_t*, size_t)>* sink = nullptr;
    const std::function<bool()>* cancelled = nullptr;
    std::string error;
    long httpCode = 0;
    uint64_t total = 0;
    bool ranged = false;
};

size_t rangeHeaderCallback(char* data, size_t size, size_t count,
                           void* userdata) {
    auto& ctx = *static_cast<RangeContext*>(userdata);
    const size_t length = size * count;
    std::string line(data, length);
    if (line.compare(0, 5, "HTTP/") == 0) {
        const size_t space = line.find(' ');
        if (space != std::string::npos)
            ctx.httpCode = std::strtol(line.c_str() + space + 1, nullptr, 10);
        return length;
    }
    std::string lower;
    lower.reserve(line.size());
    for (unsigned char c : line)
        lower.push_back(static_cast<char>(std::tolower(c)));
    const std::string key = "content-range:";
    if (lower.compare(0, key.size(), key) == 0) {
        const size_t slash = line.find('/');
        if (slash != std::string::npos)
            ctx.total = std::strtoull(line.c_str() + slash + 1, nullptr, 10);
    }
    return length;
}

size_t rangeWriteCallback(char* data, size_t size, size_t count,
                          void* userdata) {
    auto& ctx = *static_cast<RangeContext*>(userdata);
    const size_t length = size * count;
    if (ctx.cancelled && (*ctx.cancelled)())
        return 0;
    if (ctx.ranged && ctx.httpCode == 200) {
        ctx.error = kDebridRangeNotSupported;
        return 0;
    }
    if (!ctx.sink ||
        !(*ctx.sink)(reinterpret_cast<const uint8_t*>(data), length))
        return 0;
    return length;
}
} // namespace

bool fetchRange(const std::string& url, uint64_t offset, uint64_t endExclusive,
                const std::function<bool(const uint8_t*, size_t)>& sink,
                const std::function<bool()>& cancelled, std::string& error,
                uint64_t* totalOut) {
    if (!ensureCurlInitialized()) {
        error = "curl_global_init failed; network is unavailable.";
        return false;
    }
    if (endExclusive != 0 && offset >= endExclusive) {
        error = "Invalid HTTP Range.";
        return false;
    }
    CURL* curl = curl_easy_init();
    if (!curl) {
        error = "curl_easy_init failed.";
        return false;
    }

    RangeContext ctx;
    ctx.sink = &sink;
    ctx.cancelled = &cancelled;
    ctx.ranged = endExclusive != 0;

    char curlError[CURL_ERROR_SIZE];
    curlError[0] = '\0';
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 300L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "pipensx-bg/0.1");
    pipensx::curlPinScheme(curl, url);
    pipensx::curlTuneDownloadSocket(curl, nullptr);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, curlError);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, rangeHeaderCallback);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, rangeWriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);

    std::string range;
    if (endExclusive != 0) {
        range = std::to_string(offset) + "-" +
                std::to_string(endExclusive - 1);
        curl_easy_setopt(curl, CURLOPT_RANGE, range.c_str());
    } else if (offset > 0) {
        curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE,
                         static_cast<curl_off_t>(offset));
    }

    {
        std::ifstream ca(CaBundlePath, std::ios::binary);
        if (ca)
            curl_easy_setopt(curl, CURLOPT_CAINFO, CaBundlePath);
    }

    const CURLcode result = curl_easy_perform(curl);
    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_easy_cleanup(curl);
    if (totalOut)
        *totalOut = ctx.total;

    if (!ctx.error.empty()) {
        error = ctx.error;
        return false;
    }
    if (result != CURLE_OK) {
        error = curlError[0] ? std::string(curlError)
                             : std::string(curl_easy_strerror(result));
        if (httpCode)
            error += " (HTTP " + std::to_string(httpCode) + ")";
        return false;
    }
    if (ctx.ranged && httpCode != 206) {
        error = httpCode == 200
                    ? kDebridRangeNotSupported
                    : "HTTP Range returned status " + std::to_string(httpCode);
        return false;
    }
    return true;
}

bool downloadToFile(const Job& job, const std::string& destination,
                    Status& status, std::string& error) {
    if (!ensureCurlInitialized()) {
        error = "curl_global_init failed; network is unavailable.";
        return false;
    }
    const std::string partPath = destination + ".part";
    const uint64_t resumeFrom = fileSize(partPath);

    FILE* file = std::fopen(partPath.c_str(), resumeFrom ? "ab" : "wb");
    if (!file) {
        error = "Unable to create " + partPath + ".";
        return false;
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        std::fclose(file);
        error = "curl_easy_init failed.";
        return false;
    }

    TransferContext ctx;
    ctx.file = file;
    ctx.status = &status;
    ctx.partPath = partPath;
    ctx.startOffset = resumeFrom;
    ctx.lastSpeedMs = now_ms();
    ctx.lastSpeedBytes = resumeFrom;

    status.state = "downloading";
    status.file = job.name;
    status.total = 0;
    status.speedBytesPerSecond = 0;
    writeStatus(status);

    char curlError[CURL_ERROR_SIZE];
    curlError[0] = '\0';

    curl_easy_setopt(curl, CURLOPT_URL, job.url.c_str());
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 300L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "pipensx-bg/0.1");
    pipensx::curlPinScheme(curl, job.url);
    pipensx::CurlSocketTuning tuning;
    pipensx::curlTuneDownloadSocket(curl, &tuning);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, curlError);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, headerCallback);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);

    {
        std::ifstream ca(CaBundlePath, std::ios::binary);
        if (ca)
            curl_easy_setopt(curl, CURLOPT_CAINFO, CaBundlePath);
        else
            log_msg("[download] warning: %s missing; HTTPS may fail\n",
                    CaBundlePath);
    }

    if (resumeFrom > 0) {
        curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE,
                         static_cast<curl_off_t>(resumeFrom));
        log_msg("[download] resuming %s at %llu bytes\n", job.name.c_str(),
                static_cast<unsigned long long>(resumeFrom));
    }

    log_msg("[download] start '%s' url-host='%.*s'\n", job.name.c_str(),
            static_cast<int>(job.url.find('/', job.url.find("://") + 3)),
            job.url.c_str());
    const CURLcode result = curl_easy_perform(curl);

    long httpCode = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_off_t contentLength = -1;
    curl_easy_getinfo(curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &contentLength);
    long newConnections = 0;
    double totalSeconds = 0.0;
    curl_easy_getinfo(curl, CURLINFO_NUM_CONNECTS, &newConnections);
    curl_easy_getinfo(curl, CURLINFO_TOTAL_TIME, &totalSeconds);
    curl_easy_cleanup(curl);

    if (newConnections > 0) {
        log_msg("[download] socket rx requested=%d actual=%d errno=%d "
                "connects=%ld time=%.1fs avg=%llu B/s\n",
                tuning.requestedBytes, tuning.actualBytes, tuning.lastError,
                newConnections, totalSeconds,
                static_cast<unsigned long long>(
                    totalSeconds > 0 ? ctx.written / totalSeconds : 0));
        log_flush();
    }

    const uint64_t downloaded = ctx.startOffset + ctx.written;
    bool ok = result == CURLE_OK;
    if (result != CURLE_OK) {
        error = curlError[0] ? std::string(curlError)
                             : std::string(curl_easy_strerror(result));
        if (httpCode)
            error += " (HTTP " + std::to_string(httpCode) + ")";
    } else if (!ctx.error.empty()) {
        ok = false;
        error = ctx.error;
    }

    uint64_t expected = ctx.reportedTotal;
    if (expected == 0 && httpCode == 200 && contentLength > 0)
        expected = static_cast<uint64_t>(contentLength);
    if (expected == 0 && httpCode == 206 && contentLength > 0)
        expected = ctx.startOffset + static_cast<uint64_t>(contentLength);

    if (ok && expected > 0 && downloaded != expected) {
        ok = false;
        error = "Incomplete download: got " + std::to_string(downloaded) +
                " of " + std::to_string(expected) + " bytes.";
    }
    if (ok && downloaded == 0) {
        ok = false;
        error = "The server returned an empty file.";
    }

    std::fflush(file);
    fsync(fileno(file));
    std::fclose(file);

    if (!ok) {
        status.state = "error";
        status.error = error;
        status.downloaded = downloaded;
        if (expected)
            status.total = expected;
        writeStatus(status);
        log_msg("[download] failed '%s': %s\n", job.name.c_str(),
                error.c_str());
        log_flush();
        return false;
    }

    std::remove(destination.c_str());
    if (std::rename(partPath.c_str(), destination.c_str()) != 0) {
        error = "Unable to finalize " + destination + ".";
        status.state = "error";
        status.error = error;
        writeStatus(status);
        log_msg("[download] rename failed '%s'\n", job.name.c_str());
        log_flush();
        return false;
    }

    status.state = "downloaded";
    status.downloaded = downloaded;
    status.total = downloaded;
    status.speedBytesPerSecond = 0;
    status.error.clear();
    writeStatus(status);
    log_msg("[download] complete '%s' bytes=%llu http=%ld\n", job.name.c_str(),
            static_cast<unsigned long long>(downloaded), httpCode);
    log_flush();
    return true;
}

} // namespace pipensx::bg
