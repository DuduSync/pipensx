#include "notify.hpp"
#include "paths.hpp"

#include <cstdio>
#include <fstream>
#include <string>
#include <sys/stat.h>

extern "C" {
#include "core/util.h"
}

namespace pipensx::bg {
namespace {

std::string jsonEscape(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (unsigned char c : value) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char escaped[7];
                std::snprintf(escaped, sizeof(escaped), "\\u%04x", c);
                out += escaped;
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    return out;
}

} // namespace

void writeUltrahandNotification(const std::string& text,
                                const std::string& title) {
    mkdir("sdmc:/config", 0777);
    mkdir("sdmc:/config/ultrahand", 0777);
    mkdir(NotificationsDir, 0777);

    char path[256];
    std::snprintf(path, sizeof(path), "%s/pipensx-bg-%llu.notify",
                  NotificationsDir,
                  static_cast<unsigned long long>(now_ms()));
    std::ofstream out(path, std::ios::trunc);
    if (!out)
        return;
    out << "{\n"
        << "  \"title\": \"" << jsonEscape(title) << "\",\n"
        << "  \"text\": \"" << jsonEscape(text) << "\",\n"
        << "  \"font_size\": 24,\n"
        << "  \"priority\": 10\n"
        << "}\n";
}

} // namespace pipensx::bg
