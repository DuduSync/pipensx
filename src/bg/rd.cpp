#include "rd.hpp"
#include "curl_init.hpp"
#include "paths.hpp"

#include <curl/curl.h>

#include <cctype>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

extern "C" {
#include "core/util.h"
}

namespace pipensx::bg {
namespace {

std::string jsonString(const std::string& json, const std::string& key) {
    const std::string pattern = "\"" + key + "\"";
    size_t pos = json.find(pattern);
    if (pos == std::string::npos)
        return {};
    pos = json.find(':', pos + pattern.size());
    if (pos == std::string::npos)
        return {};
    pos = json.find('"', pos);
    if (pos == std::string::npos)
        return {};

    std::string out;
    for (size_t i = pos + 1; i < json.size(); ++i) {
        const char c = json[i];
        if (c == '\\') {
            if (++i >= json.size())
                break;
            const char escaped = json[i];
            switch (escaped) {
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'u': {
                if (i + 4 >= json.size())
                    return out;
                unsigned code = 0;
                for (int digit = 0; digit < 4; ++digit) {
                    const char hex = json[i + 1 + digit];
                    code <<= 4;
                    if (hex >= '0' && hex <= '9')
                        code |= static_cast<unsigned>(hex - '0');
                    else if (hex >= 'a' && hex <= 'f')
                        code |= static_cast<unsigned>(hex - 'a' + 10);
                    else if (hex >= 'A' && hex <= 'F')
                        code |= static_cast<unsigned>(hex - 'A' + 10);
                }
                i += 4;
                if (code < 0x80) {
                    out.push_back(static_cast<char>(code));
                } else if (code < 0x800) {
                    out.push_back(static_cast<char>(0xC0 | (code >> 6)));
                    out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                } else {
                    out.push_back(static_cast<char>(0xE0 | (code >> 12)));
                    out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                    out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                }
                break;
            }
            default: out.push_back(escaped); break;
            }
        } else if (c == '"') {
            break;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

size_t writeString(char* data, size_t size, size_t count, void* userdata) {
    auto* out = static_cast<std::string*>(userdata);
    out->append(data, size * count);
    return size * count;
}

bool httpPost(const std::string& url, const std::string& apiKey,
              const std::string& form, std::string& response,
              long& httpCode, std::string& error) {
    if (!ensureCurlInitialized()) {
        error = "curl_global_init failed; network is unavailable.";
        return false;
    }
    CURL* curl = curl_easy_init();
    if (!curl) {
        error = "curl_easy_init failed.";
        return false;
    }

    struct curl_slist* headers = nullptr;
    const std::string authorization = "Authorization: Bearer " + apiKey;
    headers = curl_slist_append(headers, authorization.c_str());
    headers = curl_slist_append(headers, "Content-Type: application/x-www-form-urlencoded");

    char curlError[CURL_ERROR_SIZE];
    curlError[0] = '\0';

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, form.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(form.size()));
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeString);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, curlError);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 60L);
    curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 16L * 1024L);
    curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
    curl_easy_setopt(curl, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "pipensx-bg/0.1");
    curl_easy_setopt(curl, CURLOPT_CAINFO, CaBundlePath);

    const CURLcode result = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
    curl_easy_cleanup(curl);
    curl_slist_free_all(headers);

    if (result != CURLE_OK) {
        error = curlError[0] ? std::string(curlError)
                             : std::string(curl_easy_strerror(result));
        log_msg("[rd] http failure: %s\n", error.c_str());
        return false;
    }
    log_msg("[rd] http=%ld bytes=%zu\n", httpCode, response.size());
    return true;
}

} // namespace

bool readRealDebridKey(std::string& key, std::string& error) {
    std::ifstream input(RdSettingsPath);
    if (!input) {
        error = "pipensx settings.json not found; configure Real-Debrid in pipensx first.";
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(input)),
                           std::istreambuf_iterator<char>());
    const std::string field = "\"realdebrid_api_key\"";
    size_t pos = text.find(field);
    if (pos == std::string::npos) {
        error = "realdebrid_api_key missing from pipensx settings.json.";
        return false;
    }
    pos = text.find(':', pos + field.size());
    if (pos == std::string::npos) {
        error = "realdebrid_api_key has no value.";
        return false;
    }
    pos = text.find('"', pos);
    if (pos == std::string::npos) {
        error = "realdebrid_api_key has no string value.";
        return false;
    }

    key.clear();
    for (size_t i = pos + 1; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\\') {
            if (++i >= text.size())
                break;
            key.push_back(text[i]);
        } else if (c == '"') {
            break;
        } else {
            key.push_back(c);
        }
    }
    if (key.empty()) {
        error = "realdebrid_api_key is empty; configure Real-Debrid in pipensx first.";
        return false;
    }
    return true;
}

bool unrestrictWithRealDebrid(const std::string& apiKey, const std::string& link,
                              std::string& downloadUrl, std::string& filename,
                              std::string& error) {
    if (!ensureCurlInitialized()) {
        error = "curl_global_init failed; network is unavailable.";
        return false;
    }
    CURL* escapeHandle = curl_easy_init();
    if (!escapeHandle) {
        error = "curl_easy_init failed.";
        return false;
    }
    char* escaped = curl_easy_escape(escapeHandle, link.c_str(),
                                     static_cast<int>(link.size()));
    if (!escaped) {
        curl_easy_cleanup(escapeHandle);
        error = "Unable to encode the hoster link.";
        return false;
    }
    std::string form = "link=";
    form += escaped;
    curl_free(escaped);
    curl_easy_cleanup(escapeHandle);

    std::string response;
    long httpCode = 0;
    if (!httpPost("https://api.real-debrid.com/rest/1.0/unrestrict/link",
                  apiKey, form, response, httpCode, error)) {
        return false;
    }

    downloadUrl = jsonString(response, "download");
    filename = jsonString(response, "filename");
    if (!downloadUrl.empty())
        return true;

    const std::string rdError = jsonString(response, "error");
    error = rdError.empty() ? "Real-Debrid did not return a download link."
                            : "Real-Debrid: " + rdError;
    if (httpCode)
        error += " (HTTP " + std::to_string(httpCode) + ")";
    log_msg("[rd] unrestrict failed: %s\n", error.c_str());
    return false;
}

} // namespace pipensx::bg
