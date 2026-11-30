#define TESLA_INIT_IMPL
#include <tesla.hpp>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

constexpr const char* StatusPath = "sdmc:/switch/pipensx-bg/status.txt";

struct Status {
    std::string state = "offline";
    std::string file;
    std::string error;
    uint64_t downloaded = 0;
    uint64_t total = 0;
    uint64_t speed = 0;
};

Status g_status;
uint64_t g_lastReadMs = 0;
uint64_t g_lastOkMs = 0;

uint64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(
               steady_clock::now().time_since_epoch())
        .count();
}

std::string trim(const std::string& value) {
    size_t first = 0;
    while (first < value.size() &&
           (value[first] == ' ' || value[first] == '\t' ||
            value[first] == '\r' || value[first] == '\n'))
        ++first;
    size_t last = value.size();
    while (last > first &&
           (value[last - 1] == ' ' || value[last - 1] == '\t' ||
            value[last - 1] == '\r' || value[last - 1] == '\n'))
        --last;
    return value.substr(first, last - first);
}

void readStatus() {
    Status status;
    std::FILE* file = std::fopen(StatusPath, "r");
    if (!file) {
        // writeStatus() removes/renames the file; a 500 ms read can land in
        // that gap. Keep the last good state briefly instead of flashing
        // "offline" every second.
        if (g_lastOkMs != 0 && nowMs() - g_lastOkMs < 5000)
            return;
        g_status = status;
        g_status.state = "offline";
        return;
    }

    char line[512];
    while (std::fgets(line, sizeof(line), file)) {
        const std::string text = trim(line);
        const size_t equals = text.find('=');
        if (equals == std::string::npos)
            continue;
        const std::string key = text.substr(0, equals);
        const std::string value = text.substr(equals + 1);
        if (key == "state")
            status.state = value;
        else if (key == "file")
            status.file = value;
        else if (key == "error")
            status.error = value;
        else if (key == "downloaded")
            status.downloaded = std::strtoull(value.c_str(), nullptr, 10);
        else if (key == "total")
            status.total = std::strtoull(value.c_str(), nullptr, 10);
        else if (key == "speed_bps")
            status.speed = std::strtoull(value.c_str(), nullptr, 10);
    }
    std::fclose(file);
    if (status.state.empty())
        status.state = "idle";
    g_lastOkMs = nowMs();
    g_status = status;
}

std::string bytes(uint64_t value) {
    char buffer[48];
    if (value >= 1024ull * 1024ull * 1024ull) {
        std::snprintf(buffer, sizeof(buffer), "%.2f GB",
                      static_cast<double>(value) / (1024.0 * 1024.0 * 1024.0));
    } else if (value >= 1024ull * 1024ull) {
        std::snprintf(buffer, sizeof(buffer), "%.1f MB",
                      static_cast<double>(value) / (1024.0 * 1024.0));
    } else if (value >= 1024ull) {
        std::snprintf(buffer, sizeof(buffer), "%.0f KB",
                      static_cast<double>(value) / 1024.0);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%llu B",
                      static_cast<unsigned long long>(value));
    }
    return buffer;
}

std::string progressText() {
    if (g_status.total == 0)
        return bytes(g_status.downloaded);
    const uint64_t percent = g_status.downloaded * 100 / g_status.total;
    return std::to_string(percent) + "%  " + bytes(g_status.downloaded) + " / " +
           bytes(g_status.total);
}

u32 progressPercent() {
    if (g_status.total == 0)
        return 0;
    uint64_t percent = g_status.downloaded * 100 / g_status.total;
    if (percent > 100)
        percent = 100;
    return static_cast<u32>(percent);
}

std::string speedText() {
    if (g_status.speed == 0)
        return "-";
    return bytes(g_status.speed) + "/s";
}

} // namespace

class PipensxGui : public tsl::Gui {
public:
    tsl::elm::Element* createUI() override {
        auto* frame = new tsl::elm::OverlayFrame(
            "pipensx-bg", "download em segundo plano");
        auto* list = new tsl::elm::List();

        list->addItem(new tsl::elm::CategoryHeader("Status"));
        state_ = new tsl::elm::ListItem("Estado", "offline");
        file_ = new tsl::elm::ListItem("Arquivo", "-");
        progress_ = new tsl::elm::ListItem("Progresso", "0%");
        speed_ = new tsl::elm::ListItem("Velocidade", "-");
        error_ = new tsl::elm::ListItem("Erro", "-");

        list->addItem(state_);
        list->addItem(file_);
        list->addItem(progress_);
        list->addItem(speed_);
        list->addItem(error_);

        list->addItem(new tsl::elm::CategoryHeader("Barra"));
        list->addItem(new tsl::elm::CustomDrawer([](tsl::gfx::Renderer* renderer,
                                                   s32 x, s32 y, s32 w, s32 h) {
            renderer->drawRect(x, y + 10, w, 14, renderer->a(0x3333));
            const u32 percent = progressPercent();
            if (percent > 0) {
                renderer->drawRect(x, y + 10,
                                   static_cast<s32>(w * percent / 100), 14,
                                   renderer->a(0xF00F));
            }
            renderer->drawString((std::to_string(percent) + "%").c_str(), false,
                                 x + w - 70, y + 22, 18,
                                 renderer->a(0xFFFF));
        }), 44);

        list->addItem(new tsl::elm::CategoryHeader("Dica"));
        list->addItem(new tsl::elm::ListItem(
            "Como usar", "job.txt em switch/pipensx-bg"));

        frame->setContent(list);
        return frame;
    }

    void update() override {
        const uint64_t now = nowMs();
        if (g_lastReadMs != 0 && now - g_lastReadMs < 500)
            return;
        g_lastReadMs = now;
        readStatus();
        state_->setValue(g_status.state);
        file_->setValue(g_status.file.empty() ? "-" : g_status.file);
        progress_->setValue(progressText());
        speed_->setValue(speedText());
        error_->setValue(g_status.error.empty() ? "-" : g_status.error);
    }

private:
    tsl::elm::ListItem* state_ = nullptr;
    tsl::elm::ListItem* file_ = nullptr;
    tsl::elm::ListItem* progress_ = nullptr;
    tsl::elm::ListItem* speed_ = nullptr;
    tsl::elm::ListItem* error_ = nullptr;
};

class PipensxOverlay : public tsl::Overlay {
public:
    // libtesla initializes the fs service but does not mount sdmc. Without
    // this, status.txt is unreadable and the overlay stays "offline".
    void initServices() override {
        fsdevMountSdmc();
    }

    void exitServices() override {
        fsdevUnmountDevice("sdmc");
    }

    std::unique_ptr<tsl::Gui> loadInitialGui() override {
        return initially<PipensxGui>();
    }
};

int main(int argc, char** argv) {
    return tsl::loop<PipensxOverlay>(argc, argv);
}
