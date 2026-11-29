#pragma once

#include <cstdint>
#include <string>

namespace pipensx::bg {

// Flat key=value file. It is written atomically (tmp + rename) so an FTP
// client never reads a half-written status.
struct Status {
    std::string state = "idle"; // idle, downloading, installing, installed, error
    std::string taskId;
    std::string file;
    std::string error;
    uint64_t downloaded = 0;
    uint64_t total = 0;
    uint64_t speedBytesPerSecond = 0;
    // Not serialized; lets the installer throttle status file writes while
    // NCM is being fed. Reset by each transition.
    uint64_t lastProgressMs = 0;
};

void writeStatus(const Status& status);

// Tiny liveness file the app reads to know the daemon is running and owns
// the queue. Called by writeStatus and by the idle loop.
void writeHeartbeat();

} // namespace pipensx::bg
