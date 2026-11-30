#include <switch.h>
#include <switch-ipcext.h>

#include <algorithm>
#include <csignal>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <exception>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

#include "download.hpp"
#include "install.hpp"
#include "job.hpp"
#include "notify.hpp"
#include "paths.hpp"
#include "pipe_queue.hpp"
#include "rd.hpp"
#include "remote_archive.hpp"
#include "status.hpp"

extern "C" {
#include "core/util.h"
}

u32 __nx_applet_type = AppletType_None;
// The status writer, the heartbeat thread, the log and the install reader all
// touch the SD from different threads; too few fs sessions serialise them and
// can stall the network loop behind a status write.
u32 __nx_fs_num_sessions = 8;
u32 __nx_time_service_type = TimeServiceType_System;

extern char* fake_heap_start;
extern char* fake_heap_end;

#ifndef PIPENSX_BG_HEAP_MB
#define PIPENSX_BG_HEAP_MB 32
#endif

namespace {

u64 g_heapAsked = (u64)PIPENSX_BG_HEAP_MB * 1024 * 1024;
u64 g_heapGranted = 0;

Result g_rcSetsys = 0xFFFFFFFF, g_rcFs = 0xFFFFFFFF, g_rcTime = 0xFFFFFFFF,
       g_rcSocket = 0xFFFFFFFF;
Result g_rcCsrng = 0xFFFFFFFF, g_rcNifm = 0xFFFFFFFF, g_rcNcm = 0xFFFFFFFF,
       g_rcNs = 0xFFFFFFFF, g_rcEs = 0xFFFFFFFF;
bool g_sdmcMounted = false;
bool g_installerServicesReady = false;
std::set<std::string> g_failedTasks;
NifmRequest g_nifmRequest;
bool g_nifmRequestOpen = false;

constexpr u64 kHeapStep = 2ull * 1024ull * 1024ull;
constexpr u64 kHeapMin = 2ull * 1024ull * 1024ull;

u64 claimHeap(u64 want) {
    for (u64 size = want; size > g_heapGranted; size -= kHeapStep) {
        void* base = nullptr;
        if (R_SUCCEEDED(svcSetHeapSize(&base, size))) {
            fake_heap_start = static_cast<char*>(base);
            fake_heap_end = static_cast<char*>(base) + size;
            g_heapGranted = size;
            return size;
        }
        if (size < kHeapMin + kHeapStep)
            break;
    }
    return g_heapGranted;
}

void ensureDir(const char* path) {
    mkdir(path, 0777);
}

void ensureDirectories() {
    ensureDir("sdmc:/switch");
    ensureDir(pipensx::bg::Root);
    ensureDir(pipensx::bg::DownloadsDir);
    ensureDir("sdmc:/switch/pipensx");
    ensureDir(pipensx::bg::InstallTempRoot);
    ensureDir("sdmc:/config");
    ensureDir("sdmc:/config/ultrahand");
    ensureDir(pipensx::bg::NotificationsDir);
}

bool fileExists(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    return static_cast<bool>(input);
}

u64 fileSize(const std::string& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input)
        return 0;
    const std::streamoff size = input.tellg();
    return size > 0 ? static_cast<u64>(size) : 0;
}

void writeLastResult(const std::string& state, const std::string& file,
                     const std::string& error) {
    std::ofstream out(pipensx::bg::LastResultPath, std::ios::trunc);
    if (!out)
        return;
    out << "state=" << state << "\n";
    out << "file=" << file << "\n";
    out << "error=" << error << "\n";
}

void submitNifmRequest() {
    if (R_FAILED(g_rcNifm))
        return;
    const Result created = nifmCreateRequest(&g_nifmRequest, true);
    log_msg("[bg] nifm CreateRequest rc=0x%x\n", created);
    if (R_FAILED(created))
        return;
    g_nifmRequestOpen = true;
    const Result submitted = nifmRequestSubmit(&g_nifmRequest);
    log_msg("[bg] nifm Submit rc=0x%x\n", submitted);
}

bool ensureInstallerServices() {
    // A transient failure (e.g. the first job starts while `am` is still
    // settling) must not disable installing for the rest of the daemon's
    // life: retry only the service that failed, never re-init a good one.
    if (R_FAILED(g_rcNcm))
        g_rcNcm = ncmInitialize();
    if (R_FAILED(g_rcNs))
        g_rcNs = nsInitialize();
    if (R_FAILED(g_rcEs))
        g_rcEs = esInitialize();
    const bool ready = R_SUCCEEDED(g_rcNcm) && R_SUCCEEDED(g_rcNs) &&
                       R_SUCCEEDED(g_rcEs);
    if (g_installerServicesReady != ready) {
        g_installerServicesReady = ready;
        log_msg("[bg] installer services ncm=0x%x ns=0x%x es=0x%x ready=%d\n",
                g_rcNcm, g_rcNs, g_rcEs, ready ? 1 : 0);
        log_flush();
    }
    return ready;
}

void failJob(const std::string& name, const std::string& error,
             pipensx::bg::Status& status) {
    status.state = "error";
    status.error = error;
    pipensx::bg::writeStatus(status);
    writeLastResult("error", name, error);
    pipensx::bg::writeUltrahandNotification(
        name + " falhou: " + error.substr(0, 90));
    log_msg("[bg] job failed '%s': %s\n", name.c_str(), error.c_str());
    log_flush();
}

bool installDownloadedOne(const pipensx::bg::Job& job,
                          const std::string& destination,
                          pipensx::bg::Status& status, std::string& error) {
    using namespace pipensx::bg;
    if (!ensureInstallerServices()) {
        error = "Installer services failed (ncm/ns/es); see daemon.log.";
        return false;
    }
    if (!installPackage(job, destination, status, error))
        return false;

    if (!job.keep) {
        std::remove(destination.c_str());
        std::remove((destination + ".part").c_str());
    }
    writeLastResult("installed", job.name, "");
    writeUltrahandNotification(job.name + " instalado");
    log_msg("[bg] job installed '%s'\n", job.name.c_str());
    log_flush();
    return true;
}

bool downloadAndInstallOne(const pipensx::bg::Job& job,
                           pipensx::bg::Status& status,
                           std::string& error) {
    using namespace pipensx::bg;
    status.file = job.name;
    status.state = "downloading";
    status.error.clear();
    status.downloaded = 0;
    status.total = 0;
    status.speedBytesPerSecond = 0;
    writeStatus(status);

    const std::string destination =
        std::string(DownloadsDir) + "/" + sanitizeName(job.name);
    const bool partial = fileExists(destination + ".part");
    const u64 existing = fileSize(destination);

    if (existing > 0 && !partial) {
        log_msg("[bg] reusing complete download '%s' bytes=%llu\n",
                job.name.c_str(), static_cast<unsigned long long>(existing));
        status.state = "downloaded";
        status.downloaded = existing;
        status.total = existing;
        writeStatus(status);
    } else if (!downloadToFile(job, destination, status, error)) {
        return false;
    }

    return installDownloadedOne(job, destination, status, error);
}

bool looksLikeArchive(const uint8_t* head, size_t bytes) {
    if (bytes >= 7 && std::memcmp(head, "Rar!\x1a\x07\x00", 7) == 0)
        return true;
    if (bytes >= 4 && head[0] == 'P' && head[1] == 'K' &&
        (head[2] == 3 || head[2] == 5) && (head[3] == 4 || head[3] == 6))
        return true;
    return false;
}

// Real-Debrid presents a multi-file game as one stored RAR/ZIP. Downloading
// the container and handing it to NCM installs nothing; read the archive
// directory over HTTP ranges, pull each .nsp/.nsz member, install it, and
// delete it before the next one so the SD never holds the whole game twice.
bool processArchiveLink(const pipensx::bg::Job& job, const std::string& url,
                        uint64_t archiveBytes, pipensx::bg::Status& status,
                        std::string& error) {
    using namespace pipensx::bg;
    auto neverStop = [] { return false; };
    RangeFetcher fetcher = [](const std::string& target, uint64_t offset,
                              uint64_t end,
                              const std::function<bool(const uint8_t*, size_t)>&
                                  sink,
                              const std::function<bool()>& cancelled,
                              std::string& fetchError) {
        return fetchRange(target, offset, end, sink, cancelled, fetchError);
    };
    RemoteArchive archive(url, archiveBytes, std::move(fetcher));
    if (!archive.open(neverStop, error)) {
        error = "Grouped archive: " + error;
        return false;
    }
    log_msg("[bg] archive %s members=%zu bytes=%llu\n", archive.format(),
            archive.entries().size(),
            static_cast<unsigned long long>(archiveBytes));
    log_flush();

    size_t installed = 0;
    for (size_t i = 0; i < archive.entries().size(); ++i) {
        const RemoteArchive::Entry& entry = archive.entries()[i];
        const std::string name = sanitizeName(entry.path);
        if (!isPackageName(name)) {
            log_msg("[bg] archive skip '%s'\n", entry.path.c_str());
            continue;
        }
        if (!archive.prepare(i, neverStop, error)) {
            error = "Grouped archive member: " + error;
            return false;
        }

        const std::string destination = std::string(DownloadsDir) + "/" + name;
        const std::string partPath = destination + ".part";
        std::FILE* file = std::fopen(partPath.c_str(), "wb");
        if (!file) {
            error = "Unable to create " + partPath + ".";
            return false;
        }
        status.state = "downloading";
        status.file = entry.path;
        status.error.clear();
        status.downloaded = 0;
        status.total = entry.bytes;
        status.speedBytesPerSecond = 0;
        writeStatus(status);
        log_msg("[bg] archive member %zu '%s' bytes=%llu\n", i + 1,
                entry.path.c_str(), static_cast<unsigned long long>(entry.bytes));
        log_flush();

        uint64_t written = 0;
        uint64_t lastStatusMs = 0;
        uint64_t lastSpeedMs = now_ms();
        uint64_t lastSpeedBytes = 0;
        const bool readOk = archive.read(
            i, 0, 0,
            [&](const uint8_t* data, size_t size) {
                if (std::fwrite(data, 1, size, file) != size) {
                    if (error.empty())
                        error = "Unable to write the archive member.";
                    return false;
                }
                written += size;
                const uint64_t now = now_ms();
                if (now - lastStatusMs >= 1000) {
                    lastStatusMs = now;
                    status.downloaded = written;
                    if (now > lastSpeedMs)
                        status.speedBytesPerSecond =
                            (written - lastSpeedBytes) * 1000ULL /
                            (now - lastSpeedMs);
                    lastSpeedMs = now;
                    lastSpeedBytes = written;
                    writeStatus(status);
                }
                return true;
            },
            neverStop, error);
        std::fflush(file);
        fsync(fileno(file));
        std::fclose(file);
        if (!readOk || written != entry.bytes) {
            std::remove(partPath.c_str());
            if (error.empty())
                error = "Unable to read the complete archive member.";
            return false;
        }
        std::remove(destination.c_str());
        if (std::rename(partPath.c_str(), destination.c_str()) != 0) {
            std::remove(partPath.c_str());
            error = "Unable to finalize " + destination + ".";
            return false;
        }

        Job member = job;
        member.rdId.clear();
        member.name = name;
        if (!installDownloadedOne(member, destination, status, error)) {
            std::remove(destination.c_str());
            std::remove((destination + ".part").c_str());
            return false;
        }
        ++installed;
    }
    if (installed == 0) {
        error = "The grouped archive has no .nsp/.nsz members.";
        return false;
    }
    return true;
}

bool processRdTransfer(pipensx::bg::Job job, pipensx::bg::Status& status) {
    using namespace pipensx::bg;
    std::string error;
    status.taskId = job.taskId;
    status.file = job.name;
    status.state = "resolving";
    status.error.clear();
    status.downloaded = 0;
    status.total = 0;
    status.speedBytesPerSecond = 0;
    writeStatus(status);
    log_msg("[bg] resolving RD transfer '%s'\n", job.rdId.c_str());
    log_flush();

    std::string key;
    if (!readRealDebridKey(key, error)) {
        failJob(job.name, error, status);
        return false;
    }
    log_msg("[bg] RD key ok\n");
    log_flush();

    RdTorrentInfo info;
    for (;;) {
        if (!getRdTorrentInfo(key, job.rdId, info, error)) {
            failJob(job.name, error, status);
            return false;
        }
        if (info.status == "waiting_files_selection") {
            log_msg("[bg] RD selecting all files\n");
            log_flush();
            if (!selectAllRdFiles(key, job.rdId, error)) {
                failJob(job.name, error, status);
                return false;
            }
            status.state = "rd-wait";
            status.file = job.name;
            status.error.clear();
            writeStatus(status);
            svcSleepThread(5000000000ULL);
            continue;
        }
        if (info.status == "downloaded")
            break;
        if (info.status == "error" || info.status == "dead" ||
            info.status == "magnet_error") {
            error = "Real-Debrid transfer status: " + info.status;
            failJob(job.name, error, status);
            return false;
        }
        status.state = "rd-wait";
        status.file = job.name;
        status.error.clear();
        writeStatus(status);
        log_msg("[bg] RD status=%s; waiting\n", info.status.c_str());
        log_flush();
        svcSleepThread(10000000000ULL);
    }

    if (info.links.empty()) {
        error = "Real-Debrid returned no links for the selected files.";
        failJob(job.name, error, status);
        return false;
    }
    log_msg("[bg] RD links=%zu\n", info.links.size());
    log_flush();

    size_t installable = 0;
    auto neverStop = [] { return false; };
    for (size_t i = 0; i < info.links.size(); ++i) {
        std::string download;
        std::string filename;
        if (!unrestrictWithRealDebrid(key, info.links[i], download, filename,
                                      error)) {
            failJob(job.name, error, status);
            return false;
        }
        Job fileJob = job;
        fileJob.rdId.clear();
        fileJob.url = download;

        const std::string candidate =
            filename.empty() ? std::string() : sanitizeName(filename);
        const bool direct = !candidate.empty() && isPackageName(candidate);
        if (direct) {
            fileJob.name = candidate;
        } else {
            // A multi-file game is usually one stored RAR/ZIP. Read the
            // archive directory over ranges instead of downloading a
            // container NCM can never install.
            uint8_t head[8] = {};
            size_t headBytes = 0;
            uint64_t archiveBytes = 0;
            const bool probed = fetchRange(
                download, 0, sizeof(head),
                [&](const uint8_t* data, size_t size) {
                    if (headBytes < sizeof(head)) {
                        const size_t take =
                            std::min(size, sizeof(head) - headBytes);
                        std::memcpy(head + headBytes, data, take);
                        headBytes += take;
                    }
                    return true;
                },
                neverStop, error, &archiveBytes);
            if (!probed) {
                if (error == kDebridRangeNotSupported && candidate.empty()) {
                    // Range-less direct file; fall back to a plain download.
                    fileJob.name = job.name;
                } else if (error == kDebridRangeNotSupported) {
                    error = "The CDN ignored HTTP Range; grouped archive "
                            "cannot be streamed.";
                    failJob(job.name, error, status);
                    return false;
                } else {
                    error = "Unable to inspect the Real-Debrid link: " + error;
                    failJob(job.name, error, status);
                    return false;
                }
            } else if (looksLikeArchive(head, headBytes)) {
                ++installable;
                log_msg("[bg] RD archive %zu/%zu '%s' bytes=%llu\n", i + 1,
                        info.links.size(), candidate.c_str(),
                        static_cast<unsigned long long>(archiveBytes));
                log_flush();
                if (!processArchiveLink(fileJob, download, archiveBytes, status,
                                        error)) {
                    failJob(job.name, error, status);
                    return false;
                }
                continue;
            } else if (!candidate.empty()) {
                // A sidecar (.nfo, .txt, .srt) is not installable and would
                // fail the whole task inside NCM.
                log_msg("[bg] skipping non-package '%s'\n", filename.c_str());
                log_flush();
                continue;
            } else {
                fileJob.name = job.name;
            }
        }

        ++installable;
        log_msg("[bg] RD file %zu/%zu '%s'\n", i + 1, info.links.size(),
                fileJob.name.c_str());
        log_flush();
        if (!downloadAndInstallOne(fileJob, status, error)) {
            failJob(fileJob.name, error, status);
            return false;
        }
    }
    if (installable == 0) {
        error = "The Real-Debrid transfer has no .nsp/.nsz package to install.";
        failJob(job.name, error, status);
        return false;
    }

    status.state = "installed";
    status.file = job.name;
    status.error.clear();
    writeStatus(status);
    writeLastResult("installed", job.name, "");
    writeUltrahandNotification(job.name + " instalado");
    log_msg("[bg] RD transfer installed '%s'\n", job.name.c_str());
    log_flush();
    return true;
}

std::set<std::string> readDoneSet() {
    std::set<std::string> done;
    bool migrated = false;
    {
        std::ifstream input(pipensx::bg::BgDonePath);
        std::string line;
        while (std::getline(input, line)) {
            while (!line.empty() &&
                   (line.back() == '\r' || line.back() == '\n'))
                line.pop_back();
            if (line.empty())
                continue;
            if (line.find('|') == std::string::npos) {
                // Pre-1a1a79c entries only carried the infohash. Give them an
                // empty generation so re-adding the same game with a new
                // Real-Debrid transfer is not treated as already installed.
                line += "|";
                migrated = true;
            }
            done.insert(line);
        }
    }
    if (migrated) {
        const std::string temporary =
            std::string(pipensx::bg::BgDonePath) + ".tmp";
        {
            std::ofstream out(temporary, std::ios::trunc);
            if (out)
                for (const std::string& line : done)
                    out << line << "\n";
        }
        std::remove(pipensx::bg::BgDonePath);
        std::rename(temporary.c_str(), pipensx::bg::BgDonePath);
    }
    return done;
}

void appendDone(const std::string& taskId, const std::string& rdId) {
    std::ofstream out(pipensx::bg::BgDonePath, std::ios::app);
    if (out)
        out << taskId << "|" << rdId << "\n";
}

// A done entry is "id|debrid-id". readDoneSet() migrates legacy id-only
// lines to "id|", so a re-added game with a new Real-Debrid transfer id is a
// new job instead of being skipped forever.
bool isDone(const std::set<std::string>& done, const std::string& taskId,
            const std::string& rdId) {
    return done.count(taskId + "|" + rdId) != 0;
}

bool processQueue() {
    using namespace pipensx::bg;
    std::set<std::string> done = readDoneSet();
    for (;;) {
        std::vector<PipeTask> tasks;
        std::string error;
        if (!readPipeQueue(PipeQueuePath, tasks, error)) {
            if (error.find("no pending") != std::string::npos)
                return true;
            log_msg("[bg] queue: %s\n", error.c_str());
            log_flush();
            return false;
        }
        const PipeTask* next = nullptr;
        for (const auto& task : tasks) {
            if (isDone(done, task.id, task.debridId) ||
                g_failedTasks.count(task.id))
                continue;
            next = &task;
            break;
        }
        if (!next)
            break;

        Job job;
        job.rdId = next->debridId;
        job.name = sanitizeName(next->name.empty() ? "rd-package" : next->name);
        job.id = "bg-" + sanitizeName(next->id);
        job.taskId = next->id;
        job.storage = "sd";
        job.keep = false;

        Status status;
        status.taskId = job.taskId;
        status.file = job.name;
        status.state = "queued";
        writeStatus(status);
        log_msg("[bg] queue task=%s rd=%s name=%s\n", job.taskId.c_str(),
                job.rdId.c_str(), job.name.c_str());
        log_flush();

        if (processRdTransfer(job, status)) {
            done.insert(job.taskId + "|" + job.rdId);
            appendDone(job.taskId, job.rdId);
        } else {
            // Keep a failed task out of the 5 s queue poll. A daemon restart
            // clears the session set and retries it; the app row keeps the
            // error visible.
            g_failedTasks.insert(job.taskId);
        }
    }
    return true;
}

void processQueueSafely() {
    try {
        processQueue();
    } catch (const std::exception& exception) {
        const std::string message = exception.what();
        log_msg("[bg] queue exception: %s\n", message.c_str());
        log_flush();
        pipensx::bg::Status status;
        status.state = "error";
        status.error = message;
        pipensx::bg::writeStatus(status);
    } catch (...) {
        log_msg("[bg] queue exception: unknown\n");
        log_flush();
        pipensx::bg::Status status;
        status.state = "error";
        status.error = "Unknown queue failure.";
        pipensx::bg::writeStatus(status);
    }
}

// The heartbeat must keep ticking while the main thread sits inside an RD API
// call, a stalled read or an NCM commit. If it stops, the app decides the
// daemon is gone, takes the queue back and can start the same task again.
Thread g_heartbeatThread;
alignas(0x1000) u8 g_heartbeatStack[0x4000];

void heartbeatMain(void*) {
    for (;;) {
        pipensx::bg::writeHeartbeat();
        svcSleepThread(2000000000ULL);
    }
}

bool processJob(const pipensx::bg::Job& jobOriginal) {
    using namespace pipensx::bg;
    Job job = jobOriginal;
    Status status;
    std::string error;

    if (job.queue)
        return processQueue();

    if (!job.rdId.empty())
        return processRdTransfer(job, status);

    if (job.url.empty() && !job.link.empty()) {
        status.file = job.name;
        status.state = "resolving";
        writeStatus(status);
        log_msg("[bg] resolving Real-Debrid link\n");
        log_flush();
        std::string key;
        std::string download;
        std::string filename;
        log_msg("[bg] reading RD key from settings.json\n");
        log_flush();
        if (!readRealDebridKey(key, error)) {
            failJob(job.name, error, status);
            return false;
        }
        log_msg("[bg] RD key ok\n");
        log_flush();
        if (!unrestrictWithRealDebrid(key, job.link, download, filename,
                                      error)) {
            failJob(job.name, error, status);
            return false;
        }
        job.url = download;
        if (!filename.empty()) {
            const std::string candidate = sanitizeName(filename);
            if (isPackageName(candidate))
                job.name = candidate;
        }
        log_msg("[bg] Real-Debrid resolved '%s'\n", job.name.c_str());
        log_flush();
    }

    if (!downloadAndInstallOne(job, status, error)) {
        failJob(job.name, error, status);
        return false;
    }
    return true;
}

void handleJob(const std::string& path) {
    using namespace pipensx::bg;
    svcSleepThread(2000000000ULL);

    Job job;
    std::string error;
    if (!loadJob(path, job, error)) {
        Status status;
        status.state = "error";
        status.error = error;
        failJob("job", error, status);
        const std::string failed = path + ".failed";
        std::remove(failed.c_str());
        std::rename(path.c_str(), failed.c_str());
        return;
    }

    log_msg("[bg] job '%s' storage=%s keep=%d rd=%s\n", job.name.c_str(),
            job.storage.c_str(), job.keep ? 1 : 0, job.rdId.c_str());
    log_flush();
    const bool ok = processJob(job);
    const std::string failed = path + ".failed";
    std::remove(failed.c_str());
    if (ok)
        std::remove(path.c_str());
    else
        std::rename(path.c_str(), failed.c_str());
}

void handleJobSafely(const std::string& path) {
    try {
        handleJob(path);
    } catch (const std::exception& exception) {
        const std::string message = exception.what();
        log_msg("[bg] uncaught exception: %s\n", message.c_str());
        log_flush();
        pipensx::bg::Status status;
        status.state = "error";
        status.error = message;
        failJob("job", message, status);
        const std::string failed = path + ".failed";
        std::remove(failed.c_str());
        std::rename(path.c_str(), failed.c_str());
    } catch (...) {
        log_msg("[bg] uncaught non-std exception\n");
        log_flush();
        pipensx::bg::Status status;
        status.state = "error";
        status.error = "Unknown failure.";
        failJob("job", "Unknown failure.", status);
        const std::string failed = path + ".failed";
        std::remove(failed.c_str());
        std::rename(path.c_str(), failed.c_str());
    }
}

} // namespace

extern "C" void __libnx_initheap(void) {
    claimHeap(g_heapAsked);
}

extern "C" void __appInit(void) {
    static const SocketInitConfig socketConfig = {
        .tcp_tx_buf_size = 0x4000,
        // Match the app's proven profile: a 32 KiB initial receive window
        // caps a single HTTPS stream at ~RTT-bound dial-up speeds on Wi-Fi
        // (measured ~128 KiB/s at ~200 ms RTT). 256 KiB opens the window
        // immediately; the bsd service can still grow it to 1 MiB.
        .tcp_rx_buf_size = 0x40000,
        .tcp_tx_buf_max_size = 0x20000,
        .tcp_rx_buf_max_size = 0x100000,
        .udp_tx_buf_size = 0x2400,
        .udp_rx_buf_size = 0xA500,
        .sb_efficiency = 4,
        .num_bsd_sessions = 8,
        .bsd_service_type = BsdServiceType_System,
    };

    smInitialize();

    g_rcSetsys = setsysInitialize();
    if (R_SUCCEEDED(g_rcSetsys)) {
        SetSysFirmwareVersion fw {};
        if (R_SUCCEEDED(setsysGetFirmwareVersion(&fw)))
            hosversionSet(MAKEHOSVERSION(fw.major, fw.minor, fw.micro));
        setsysExit();
    }

    g_rcFs = fsInitialize();
    if (R_SUCCEEDED(g_rcFs)) {
        for (int attempt = 0; attempt < 20; ++attempt) {
            if (fsdevMountSdmc() == 0) {
                g_sdmcMounted = true;
                break;
            }
            svcSleepThread(500000000ULL);
        }
    }

    g_rcTime = timeInitialize();
    g_rcSocket = socketInitialize(&socketConfig);
    g_rcCsrng = csrngInitialize();
    g_rcNifm = nifmInitialize(NifmServiceType_System);

    // ncm/ns/es are deliberately NOT initialized at boot. A sysmodule that
    // talks to the application manager while the console is still bringing
    // services up can take `am` down with it (2001-0132 / am-sysmodule).
    // They are started lazily by ensureInstallerServices(), only when a job
    // actually needs to install something.
    signal(SIGPIPE, SIG_IGN);
}

extern "C" void __appExit(void) {
    if (g_nifmRequestOpen)
        nifmRequestClose(&g_nifmRequest);
    if (R_SUCCEEDED(g_rcEs))
        esExit();
    if (R_SUCCEEDED(g_rcNs))
        nsExit();
    if (R_SUCCEEDED(g_rcNcm))
        ncmExit();
    if (R_SUCCEEDED(g_rcNifm))
        nifmExit();
    if (R_SUCCEEDED(g_rcCsrng))
        csrngExit();
    if (R_SUCCEEDED(g_rcSocket))
        socketExit();
    if (R_SUCCEEDED(g_rcTime))
        timeExit();
    if (g_sdmcMounted)
        fsdevUnmountAll();
    if (R_SUCCEEDED(g_rcFs))
        fsExit();
    smExit();
}

int main(int, char**) {
    ensureDirectories();
    if (g_sdmcMounted)
        log_init(pipensx::bg::LogPath);

    log_msg("[bg] start heap=%llu/%llu sdmc=%d rc setsys=0x%x fs=0x%x "
            "time=0x%x socket=0x%x csrng=0x%x nifm=0x%x ncm=0x%x "
            "ns=0x%x es=0x%x\n",
            static_cast<unsigned long long>(g_heapGranted),
            static_cast<unsigned long long>(g_heapAsked),
            g_sdmcMounted ? 1 : 0, g_rcSetsys, g_rcFs, g_rcTime, g_rcSocket,
            g_rcCsrng, g_rcNifm, g_rcNcm, g_rcNs, g_rcEs);

    if (R_FAILED(g_rcFs) || !g_sdmcMounted) {
        // Nothing can be logged to SD; park instead of crashing the boot.
        for (;;)
            svcSleepThread(1000000000ULL);
    }

    submitNifmRequest();

    pipensx::bg::Status idle;
    pipensx::bg::writeStatus(idle);

    if (R_SUCCEEDED(threadCreate(&g_heartbeatThread, heartbeatMain, nullptr,
                                 g_heartbeatStack, sizeof(g_heartbeatStack),
                                 0x2C, -2)))
        threadStart(&g_heartbeatThread);
    else
        log_msg("[bg] heartbeat thread failed to start\n");

    uint64_t lastQueuePoll = 0;
    for (;;) {
        if (fileExists(pipensx::bg::HandoffPath))
            handleJobSafely(pipensx::bg::HandoffPath);
        else if (fileExists(pipensx::bg::JobPath))
            handleJobSafely(pipensx::bg::JobPath);
        else if (now_ms() - lastQueuePoll >= 5000) {
            lastQueuePoll = now_ms();
            processQueueSafely();
        }
        svcSleepThread(1000000000ULL);
    }
}
