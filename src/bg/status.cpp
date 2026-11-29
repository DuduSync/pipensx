#include "status.hpp"
#include "paths.hpp"

#include <cstdio>
#include <fstream>
#include <string>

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

void writeStatus(const Status& status) {
    const std::string temporary = std::string(StatusPath) + ".tmp";
    {
        std::ofstream out(temporary, std::ios::trunc);
        if (!out)
            return;
        out << "state=" << oneLine(status.state) << "\n";
        out << "file=" << oneLine(status.file) << "\n";
        out << "downloaded=" << status.downloaded << "\n";
        out << "total=" << status.total << "\n";
        out << "speed_bps=" << status.speedBytesPerSecond << "\n";
        out << "error=" << oneLine(status.error) << "\n";
    }
    std::remove(StatusPath);
    std::rename(temporary.c_str(), StatusPath);
}

} // namespace pipensx::bg
