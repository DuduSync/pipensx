#pragma once

#include <string>

namespace pipensx::bg {

// Reads realdebrid_api_key from the pipensx settings.json the app already
// uses. The key never leaves the console and is never logged.
bool readRealDebridKey(std::string& key, std::string& error);

// POST /unrestrict/link. Accepts a 1fichier/MediaFire/Mega (or any RD
// supported hoster) URL and returns the direct HTTPS URL.
bool unrestrictWithRealDebrid(const std::string& apiKey, const std::string& link,
                              std::string& downloadUrl, std::string& filename,
                              std::string& error);

} // namespace pipensx::bg
