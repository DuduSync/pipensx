#pragma once

#include "job.hpp"
#include "status.hpp"

#include <string>

namespace pipensx::bg {

// Downloads `job.url` to `destination` (the final path, without .part).
// A previous .part is resumed when the server honors Range. Returns false and
// fills `error` on failure; the partial file is kept for the next attempt.
bool downloadToFile(const Job& job, const std::string& destination,
                    Status& status, std::string& error);

} // namespace pipensx::bg
