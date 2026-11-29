#pragma once

#include "job.hpp"
#include "status.hpp"

#include <string>

namespace pipensx::bg {

// Installs one already-downloaded NSP/NSZ through the same NCM backend the
// pipensx app uses. `path` is a local file on the SD card.
bool installPackage(const Job& job, const std::string& path, Status& status,
                    std::string& error);

} // namespace pipensx::bg
