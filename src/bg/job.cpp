#include "job.hpp"

#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>

extern "C" {
#include "core/util.h"
}

namespace pipensx::bg {
namespace {

std::string trim(const std::string& value) {
    size_t first = 0;
    while (first < value.size() &&
           std::isspace(static_cast<unsigned char>(value[first])))
        ++first;
    size_t last = value.size();
    while (last > first &&
           std::isspace(static_cast<unsigned char>(value[last - 1])))
        --last;
    return value.substr(first, last - first);
}

std::string lower(std::string value) {
    for (char& c : value)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return value;
}

std::string baseNameFromUrl(const std::string& url) {
    size_t end = url.find_first_of("?#");
    std::string path = end == std::string::npos ? url : url.substr(0, end);
    size_t slash = path.find_last_of('/');
    if (slash != std::string::npos)
        path = path.substr(slash + 1);
    return path;
}

bool hasPackageExtension(const std::string& name) {
    const std::string lowerName = lower(name);
    return lowerName.size() > 4 &&
           (lowerName.compare(lowerName.size() - 4, 4, ".nsp") == 0 ||
            lowerName.compare(lowerName.size() - 4, 4, ".nsz") == 0);
}

} // namespace

bool isPackageName(const std::string& name) {
    return hasPackageExtension(name);
}

std::string sanitizeName(const std::string& name) {
    std::string result;
    result.reserve(name.size());
    bool lastUnderscore = false;
    for (unsigned char c : name) {
        const bool plain = std::isalnum(c) || c == '.' || c == '-' || c == '_' ||
                           c >= 0x80;
        if (plain) {
            result.push_back(static_cast<char>(c));
            lastUnderscore = false;
        } else if (!lastUnderscore) {
            result.push_back('_');
            lastUnderscore = true;
        }
    }
    while (!result.empty() && (result.back() == '.' || result.back() == '_'))
        result.pop_back();
    if (result.empty() || result == "." || result == "..")
        result = "package.nsp";
    return result;
}

bool loadJob(const std::string& path, Job& job, std::string& error) {
    std::ifstream input(path);
    if (!input) {
        error = "job.txt not found";
        return false;
    }

    std::string line;
    while (std::getline(input, line)) {
        line = trim(line);
        if (line.empty() || line[0] == '#')
            continue;
        const size_t equals = line.find('=');
        if (equals == std::string::npos)
            continue;
        const std::string key = lower(trim(line.substr(0, equals)));
        const std::string value = trim(line.substr(equals + 1));
        if (key == "url")
            job.url = value;
        else if (key == "link")
            job.link = value;
        else if (key == "rd-id")
            job.rdId = value;
        else if (key == "queue")
            job.queue = value == "1" || lower(value) == "true" ||
                         lower(value) == "yes";
        else if (key == "name")
            job.name = value;
        else if (key == "sha256")
            job.sha256 = lower(value);
        else if (key == "id")
            job.id = value;
        else if (key == "storage")
            job.storage = lower(value);
        else if (key == "keep")
            job.keep = value == "1" || lower(value) == "true" ||
                       lower(value) == "yes";
    }

    const bool hasUrl = !job.url.empty();
    const bool hasLink = !job.link.empty();
    const bool hasRd = !job.rdId.empty();
    const int sourceCount = (hasUrl ? 1 : 0) + (hasLink ? 1 : 0) +
                            (hasRd ? 1 : 0);
    if (job.queue) {
        if (sourceCount != 0) {
            error = "queue job must not have url=, link= or rd-id=";
            return false;
        }
        job.name = "queue";
        job.storage = "sd";
        job.keep = false;
        if (job.id.empty()) {
            char id[48];
            std::snprintf(id, sizeof(id), "queue-%llu",
                          static_cast<unsigned long long>(now_ms()));
            job.id = id;
        }
        job.id = sanitizeName(job.id);
        return true;
    }
    if (sourceCount != 1) {
        error = "job must have exactly one of url=, link=, rd-id=";
        return false;
    }
    if (hasUrl || hasLink) {
        const std::string& source = hasUrl ? job.url : job.link;
        if (source.compare(0, 8, "https://") != 0 &&
            source.compare(0, 7, "http://") != 0) {
            error = "job.url/link must start with https:// (or http:// for a LAN test)";
            return false;
        }
    }
    if (hasRd && job.rdId.find_first_of("/?#") != std::string::npos) {
        error = "job.rd-id is invalid";
        return false;
    }
    if (job.storage != "sd" && job.storage != "nand")
        job.storage = "sd";

    if (job.name.empty()) {
        if (hasUrl)
            job.name = baseNameFromUrl(job.url);
        else if (hasLink)
            job.name = "package.nsp";
        else
            job.name = "rd-" + job.rdId;
    }
    if (hasUrl || hasLink) {
        if (!hasPackageExtension(job.name)) {
            // A redirect/hoster URL often ends in a random token. Keep the
            // user's name when it has no extension by appending the default.
            job.name += ".nsp";
        }
        job.name = sanitizeName(job.name);
        if (!hasPackageExtension(job.name)) {
            error = "job.name must end with .nsp or .nsz";
            return false;
        }
    } else {
        job.name = sanitizeName(job.name);
        if (job.name.empty())
            job.name = "rd-package";
    }

    if (job.id.empty()) {
        char id[48];
        std::snprintf(id, sizeof(id), "bg-%llu",
                      static_cast<unsigned long long>(now_ms()));
        job.id = id;
    }
    job.id = sanitizeName(job.id);
    return true;
}

} // namespace pipensx::bg
