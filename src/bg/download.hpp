#pragma once

#include "job.hpp"
#include "status.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace pipensx::bg {

// Downloads `job.url` to `destination` (the final path, without .part).
// A previous .part is resumed when the server honors Range. Returns false and
// fills `error` on failure; the partial file is kept for the next attempt.
bool downloadToFile(const Job& job, const std::string& destination,
                    Status& status, std::string& error);

// Bounded HTTP Range read. `endExclusive == 0` means "to EOF". The sink
// returns false to abort. On a server that ignores Range (HTTP 200) this
// fails with kDebridRangeNotSupported and never treats the body as a slice.
bool fetchRange(const std::string& url, uint64_t offset, uint64_t endExclusive,
                const std::function<bool(const uint8_t*, size_t)>& sink,
                const std::function<bool()>& cancelled, std::string& error,
                uint64_t* totalOut = nullptr);

} // namespace pipensx::bg
