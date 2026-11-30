#include "status.hpp"
#include "paths.hpp"

#include <cstdio>
#include <fstream>
#include <string>

extern "C" {
#include "core/util.h"
}

namespace pipensx::bg {
namespace {

std::string oneLine(std::string value) {
    for (char& c : value) {
        if (c == '\n' || c == '\r')
            c = ' ';
    }
    return value;
}

} // namespace

void writeHeartbeat() {
    std::ofstream out(BgHeartbeatPath, std::ios::trunc);
    if (!out)
        return;
    out << "active=1\n";
    out << "updated=" << now_ms() << "\n";
}

void writeStatus(const Status& status) {
    const std::string temporary = std::string(StatusPath) + ".tmp";
    {
        std::ofstream out(temporary, std::ios::trunc);
        if (!out)
            return;
        out << "state=" << oneLine(status.state) << "\n";
        out << "task=" << oneLine(status.taskId) << "\n";
        out << "file=" << oneLine(status.file) << "\n";
        out << "downloaded=" << status.downloaded << "\n";
        out << "total=" << status.total << "\n";
        out << "speed_bps=" << status.speedBytesPerSecond << "\n";
        out << "error=" << oneLine(status.error) << "\n";
    }
    std::remove(StatusPath);
    std::rename(temporary.c_str(), StatusPath);
    writeHeartbeat();
}

} // namespace pipensx::bg
