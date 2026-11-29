#pragma once

#include <string>

namespace pipensx::bg {

struct Job {
    // Direct HTTPS link to one package (NSP or NSZ). A Real-Debrid
    // unrestricted link is exactly this.
    std::string url;
    // Final file name. Derived from the URL when omitted; the extension
    // decides whether the installer expects plain NSP or NCZ-compressed NSZ.
    std::string name;
    // Optional lowercase hex SHA-256 of the package.
    std::string sha256;
    // Stable id used for the install workspace. Never contains a slash.
    std::string id;
    // "sd" (default) or "nand".
    std::string storage = "sd";
    // Keep the downloaded package after a successful install.
    bool keep = false;
};

// Reads job.txt. Returns false when the file is missing or malformed.
bool loadJob(const std::string& path, Job& job, std::string& error);

// Replaces anything that could escape the downloads folder or confuse the
// installer's per-task workspace. Keeps UTF-8 bytes and .-_.
std::string sanitizeName(const std::string& name);

} // namespace pipensx::bg
