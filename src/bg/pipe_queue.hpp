#pragma once

#include <string>
#include <vector>

namespace pipensx::bg {

// One Real-Debrid task from the pipensx app's queue.bencode. Only the fields
// the daemon needs: the app task id (the sync key), the RD transfer id and
// the label.
struct PipeTask {
    std::string id;
    std::string name;
    std::string debridId;
    std::string status;
    std::string provider;
    std::string source;
    std::string mode;
};

// Reads the app queue and returns the RD tasks that still need work.
bool readPipeQueue(const std::string& path, std::vector<PipeTask>& tasks,
                   std::string& error);

} // namespace pipensx::bg
