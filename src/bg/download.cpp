#include "download.hpp"
#include "curl_init.hpp"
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

} // namespace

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
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 512L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 120L);
    curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 64L * 1024L);
    curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
    curl_easy_setopt(curl, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "pipensx-bg/0.1");
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS,
                     CURLPROTO_HTTP | CURLPROTO_HTTPS);
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS,
                     CURLPROTO_HTTP | CURLPROTO_HTTPS);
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
    curl_easy_cleanup(curl);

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
