#include <switch.h>
#include <switch-ipcext.h>

#include <csignal>
#include <cstdio>
#include <cstring>
#include <exception>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <sys/stat.h>

#include "download.hpp"
#include "install.hpp"
#include "job.hpp"
#include "notify.hpp"
#include "paths.hpp"
#include "pipe_queue.hpp"
#include "rd.hpp"
#include "status.hpp"

extern "C" {
#include "core/util.h"
}

u32 __nx_applet_type = AppletType_None;
u32 __nx_fs_num_sessions = 1;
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
    if (g_installerServicesReady) {
        return R_SUCCEEDED(g_rcNcm) && R_SUCCEEDED(g_rcNs) &&
               R_SUCCEEDED(g_rcEs);
    }
    g_rcNcm = ncmInitialize();
    g_rcNs = nsInitialize();
    g_rcEs = esInitialize();
    g_installerServicesReady = true;
    log_msg("[bg] installer services ncm=0x%x ns=0x%x es=0x%x\n",
            g_rcNcm, g_rcNs, g_rcEs);
    log_flush();
    return R_SUCCEEDED(g_rcNcm) && R_SUCCEEDED(g_rcNs) &&
           R_SUCCEEDED(g_rcEs);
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

    const std::string destination = std::string(DownloadsDir) + "/" + job.name;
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
        if (!filename.empty()) {
            const std::string candidate = sanitizeName(filename);
            if (isPackageName(candidate))
                fileJob.name = candidate;
        }
        log_msg("[bg] RD file %zu/%zu '%s'\n", i + 1, info.links.size(),
                fileJob.name.c_str());
        log_flush();
        if (!downloadAndInstallOne(fileJob, status, error)) {
            failJob(fileJob.name, error, status);
            return false;
        }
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
    std::ifstream input(pipensx::bg::BgDonePath);
    std::string line;
    while (std::getline(input, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
            line.pop_back();
        if (!line.empty())
            done.insert(line);
    }
    return done;
}

void appendDone(const std::string& taskId) {
    std::ofstream out(pipensx::bg::BgDonePath, std::ios::app);
    if (out)
        out << taskId << "\n";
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
            if (done.count(task.id) || g_failedTasks.count(task.id))
                continue;
            next = &task;
            break;
        }
        if (!next)
            break;

        Job job;
        job.rdId = next->debridId;
        job.name = next->name.empty() ? "rd-package" : next->name;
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
            done.insert(job.taskId);
            appendDone(job.taskId);
        } else {
            // Keep a failed task out of the 5 s queue poll. A daemon restart
            // clears the session set and retries it; the app row keeps the
            // error visible.
            g_failedTasks.insert(job.taskId);
        }
    }
    return true;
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
        .tcp_rx_buf_size = 0x8000,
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

    uint64_t lastQueuePoll = 0;
    for (;;) {
        pipensx::bg::writeHeartbeat();
        if (fileExists(pipensx::bg::HandoffPath))
            handleJobSafely(pipensx::bg::HandoffPath);
        else if (fileExists(pipensx::bg::JobPath))
            handleJobSafely(pipensx::bg::JobPath);
        else if (now_ms() - lastQueuePoll >= 5000) {
            lastQueuePoll = now_ms();
            processQueue();
        }
        svcSleepThread(1000000000ULL);
    }
}
