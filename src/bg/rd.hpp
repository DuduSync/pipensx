#pragma once

#include <string>
#include <vector>

namespace pipensx::bg {

// Reads realdebrid_api_key from the pipensx settings.json the app already
// uses. The key never leaves the console and is never logged.
bool readRealDebridKey(std::string& key, std::string& error);

// POST /unrestrict/link. Accepts a 1fichier/MediaFire/Mega (or any RD
// supported hoster) URL and returns the direct HTTPS URL.
bool unrestrictWithRealDebrid(const std::string& apiKey, const std::string& link,
                              std::string& downloadUrl, std::string& filename,
                              std::string& error);

struct RdTorrentInfo {
    std::string status;
    std::vector<std::string> links;
};

// GET /torrents/info/{id}. `links` are the host links of the selected files.
bool getRdTorrentInfo(const std::string& apiKey, const std::string& id,
                      RdTorrentInfo& info, std::string& error);

// POST /torrents/selectFiles/{id} with files=all.
bool selectAllRdFiles(const std::string& apiKey, const std::string& id,
                      std::string& error);

} // namespace pipensx::bg
