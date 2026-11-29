#include "install.hpp"
#include "paths.hpp"

#include "install/install_backend.hpp"
#include "install/package_stream.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

extern "C" {
#include "core/util.h"
}

namespace pipensx::bg {
namespace {

bool isCompressed(const std::string& path) {
    std::string lower = path;
    for (char& c : lower)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return lower.size() > 4 &&
           lower.compare(lower.size() - 4, 4, ".nsz") == 0;
}

uint64_t localFileSize(std::FILE* file) {
    if (std::fseek(file, 0, SEEK_END) != 0)
        return 0;
    const long size = std::ftell(file);
    std::fseek(file, 0, SEEK_SET);
    return size > 0 ? static_cast<uint64_t>(size) : 0;
}

} // namespace

bool installPackage(const Job& job, const std::string& path, Status& status,
                    std::string& error) {
    using namespace pipensx::install;

    std::FILE* input = std::fopen(path.c_str(), "rb");
    if (!input) {
        error = "Unable to open the downloaded package.";
        return false;
    }
    const uint64_t packageSize = localFileSize(input);
    if (packageSize == 0) {
        std::fclose(input);
        error = "The downloaded package is empty.";
        return false;
    }

    const InstallStorageTarget target =
        job.storage == "nand" ? InstallStorageTarget::Nand
                              : InstallStorageTarget::SdCard;
    auto backend = createInstallBackend(Root, target);
    if (!backend) {
        std::fclose(input);
        error = "Unable to create the install backend.";
        return false;
    }

    if (!backend->beginPackage(job.id, job.name)) {
        std::fclose(input);
        error = backend->error().empty() ? "beginPackage failed."
                                         : backend->error();
        return false;
    }

    log_msg("[install] begin '%s' bytes=%llu target=%s\n", job.name.c_str(),
            static_cast<unsigned long long>(packageSize),
            job.storage == "nand" ? "nand" : "sd");

    status.state = "installing";
    status.file = job.name;
    status.downloaded = 0;
    status.total = packageSize;
    status.speedBytesPerSecond = 0;
    status.error.clear();
    writeStatus(status);

    PackageCallbacks callbacks;    callbacks.skipFile = [&backend](const std::string& name) {
        return backend->shouldSkipFile(name);
    };
    callbacks.beginFile = [&backend, &error](const std::string& name,
                                             uint64_t size) {
        if (backend->beginFile(name, size))
            return true;
        if (error.empty())
            error = backend->error();
        return false;
    };
    callbacks.setFileSize = [&backend, &error](uint64_t size) {
        if (backend->setFileSize(size))
            return true;
        if (error.empty())
            error = backend->error();
        return false;
    };
    callbacks.writeFile = [&backend, &status, &error](const uint8_t* data,
                                                      size_t size) {
        if (!backend->writeFile(data, size)) {
            if (error.empty())
                error = backend->error();
            return false;
        }
        const uint64_t now = now_ms();
        if (now - status.lastProgressMs >= 500) {
            status.lastProgressMs = now;
            status.downloaded = backend->installedBytes();
            const uint64_t expected = backend->expectedBytes();
            if (expected)
                status.total = expected;
            writeStatus(status);
        }
        return true;
    };
    callbacks.endFile = [&backend, &error] {
        if (backend->endFile())
            return true;
        if (error.empty())
            error = backend->error();
        return false;
    };

    PackageStream stream(isCompressed(path), std::move(callbacks), job.id);
    std::vector<uint8_t> buffer(1u << 20);
    uint64_t consumed = 0;
    bool readOk = true;
    while (consumed < packageSize) {
        const size_t wanted = static_cast<size_t>(
            std::min<uint64_t>(buffer.size(), packageSize - consumed));
        const size_t read = std::fread(buffer.data(), 1, wanted, input);
        if (read == 0) {
            readOk = false;
            break;
        }
        consumed += read;
        if (!stream.write(buffer.data(), read)) {
            readOk = false;
            if (error.empty())
                error = stream.error().empty() ? "Package stream failed."
                                                : stream.error();
            break;
        }
    }
    if (std::ferror(input))
        readOk = false;
    std::fclose(input);

    if (!readOk || consumed != packageSize) {
        if (error.empty())
            error = "Unable to read the complete package.";
        backend->rollbackPackage();
        status.state = "error";
        status.error = error;
        writeStatus(status);
        log_msg("[install] failed '%s': %s\n", job.name.c_str(), error.c_str());
        log_flush();
        return false;
    }
    if (!stream.finish()) {
        if (error.empty())
            error = stream.error().empty() ? "Package stream did not finish."
                                            : stream.error();
        backend->rollbackPackage();
        status.state = "error";
        status.error = error;
        writeStatus(status);
        log_msg("[install] failed '%s': %s\n", job.name.c_str(), error.c_str());
        log_flush();
        return false;
    }

    bool alreadyInstalled = false;
    if (!backend->commitPackage(alreadyInstalled)) {
        if (error.empty())
            error = backend->error().empty() ? "commitPackage failed."
                                             : backend->error();
        backend->rollbackPackage();
        status.state = "error";
        status.error = error;
        writeStatus(status);
        log_msg("[install] failed '%s': %s\n", job.name.c_str(), error.c_str());
        log_flush();
        return false;
    }

    status.state = "installed";
    status.downloaded = backend->installedBytes();
    status.total = status.downloaded;
    status.speedBytesPerSecond = 0;
    status.error.clear();
    writeStatus(status);
    log_msg("[install] complete '%s' installed=%llu already=%d\n",
            job.name.c_str(),
            static_cast<unsigned long long>(status.downloaded),
            alreadyInstalled ? 1 : 0);
    log_flush();
    return true;
}

} // namespace pipensx::bg
