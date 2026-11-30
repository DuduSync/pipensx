#pragma once

namespace pipensx::bg {

// Everything the background daemon owns lives under one SD folder so a bad
// build can be removed without touching the pipensx app or its queue.
inline constexpr const char* Root = "sdmc:/switch/pipensx-bg";
inline constexpr const char* JobPath = "sdmc:/switch/pipensx-bg/job.txt";
inline constexpr const char* JobFailedPath = "sdmc:/switch/pipensx-bg/job.failed";
inline constexpr const char* HandoffPath = "sdmc:/switch/pipensx-bg/handoff.txt";
inline constexpr const char* HandoffFailedPath = "sdmc:/switch/pipensx-bg/handoff.failed";
inline constexpr const char* PipeQueuePath = "sdmc:/switch/pipensx/queue.bencode";
inline constexpr const char* BgDonePath = "sdmc:/switch/pipensx-bg/bg-done.txt";
inline constexpr const char* BgHeartbeatPath = "sdmc:/switch/pipensx-bg/bg-heartbeat.txt";
inline constexpr const char* SafeModePath = "sdmc:/switch/pipensx-bg/safe.txt";
inline constexpr const char* StatusPath = "sdmc:/switch/pipensx-bg/status.txt";
inline constexpr const char* LogPath = "sdmc:/switch/pipensx-bg/daemon.log";
inline constexpr const char* DownloadsDir = "sdmc:/switch/pipensx-bg/downloads";
inline constexpr const char* LastResultPath = "sdmc:/switch/pipensx-bg/last-result.txt";
inline constexpr const char* CaBundlePath = "sdmc:/switch/pipensx-bg/cacert.pem";
inline constexpr const char* NotificationsDir = "sdmc:/config/ultrahand/notifications";
inline constexpr const char* InstallTempRoot = "sdmc:/switch/pipensx/install-temp";
inline constexpr const char* RdSettingsPath = "sdmc:/switch/pipensx/settings.json";

} // namespace pipensx::bg
