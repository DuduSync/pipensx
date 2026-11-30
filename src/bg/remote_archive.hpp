#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace pipensx::bg {

// Fetcher reported HTTP 200 for a bounded Range request: the server ignored
// Range. Never treat a 200 body as a mid-file slice.
inline constexpr const char* kDebridRangeNotSupported = "range-not-supported";

// endExclusive == 0 means "to EOF". A non-zero end is exclusive and must be
// served as HTTP 206.
using RangeFetcher = std::function<bool(
    const std::string& url, uint64_t offset, uint64_t endExclusive,
    const std::function<bool(const uint8_t*, size_t)>& sink,
    const std::function<bool()>& cancelled, std::string& error)>;

// Reads only the ZIP directory / RAR4 headers and the chosen members through
// HTTP ranges. No archive-sized RAM buffer and no temporary copy of the whole
// archive on the SD card are required.
class RemoteArchive {
public:
    struct Entry {
        std::string path;
        uint64_t bytes = 0, packedBytes = 0, headerOffset = 0, dataOffset = 0;
        uint32_t crc = 0;
        uint16_t method = 0, flags = 0;
        bool prepared = false, symlink = false;
    };
    RemoteArchive(std::string url, uint64_t bytes, RangeFetcher fetcher);
    bool open(const std::function<bool()>& stopped, std::string& error);
    const std::vector<Entry>& entries() const { return entries_; }
    const char* format() const { return rar4_ ? "RAR4" : "ZIP"; }
    // Validate each wanted member before any package is committed.
    bool prepare(size_t index, const std::function<bool()>& stopped,
                 std::string& error);
    bool read(size_t index, uint64_t offset, uint64_t end,
              const std::function<bool(const uint8_t*, size_t)>& sink,
              const std::function<bool()>& stopped, std::string& error) const;

private:
    bool openRar4(const std::function<bool()>& stopped, std::string& error);
    bool readBytes(uint64_t offset, size_t bytes, std::vector<uint8_t>& out,
                   const std::function<bool()>& stopped,
                   std::string& error) const;
    std::string url_;
    uint64_t bytes_, directoryOffset_ = 0;
    RangeFetcher fetcher_;
    std::vector<Entry> entries_;
    bool rar4_ = false;
};

} // namespace pipensx::bg
