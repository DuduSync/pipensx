#include "pipe_queue.hpp"

#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

extern "C" {
#include "core/bencode.h"
}

namespace pipensx::bg {
namespace {

std::string fieldString(const be_node_t& dict, const char* key) {
    be_node_t value {};
    if (!be_dict_get(dict.buf, dict.buf + dict.raw_len, key,
                     std::strlen(key), &value))
        return {};
    if (value.type != BE_STR)
        return {};
    return std::string(value.sval, value.slen);
}

} // namespace

bool readPipeQueue(const std::string& path, std::vector<PipeTask>& tasks,
                   std::string& error) {
    tasks.clear();
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        error = "pipensx queue.bencode not found.";
        return false;
    }
    const std::string payload((std::istreambuf_iterator<char>(input)),
                              std::istreambuf_iterator<char>());
    if (payload.empty()) {
        error = "pipensx queue.bencode is empty.";
        return false;
    }

    const char* cursor = payload.data();
    const char* end = payload.data() + payload.size();
    be_node_t root {};
    if (!be_decode(&cursor, end, &root) || root.type != BE_DICT) {
        error = "pipensx queue.bencode is not a bencode dict.";
        return false;
    }

    be_node_t tasksNode {};
    if (!be_dict_get(root.buf, root.buf + root.raw_len, "tasks",
                     std::strlen("tasks"), &tasksNode) ||
        tasksNode.type != BE_LIST) {
        error = "pipensx queue has no tasks list.";
        return false;
    }

    const char* listCursor = tasksNode.buf + 1;
    const char* listEnd = tasksNode.buf + tasksNode.raw_len;
    be_node_t item {};
    while (listCursor < listEnd && be_list_next(&listCursor, listEnd, &item)) {
        if (item.type != BE_DICT)
            continue;
        PipeTask task;
        task.id = fieldString(item, "id");
        task.name = fieldString(item, "name");
        task.debridId = fieldString(item, "debrid-id");
        task.status = fieldString(item, "status");
        task.provider = fieldString(item, "provider");
        task.source = fieldString(item, "source");
        task.mode = fieldString(item, "mode");
        if (task.id.empty() || task.debridId.empty())
            continue;
        if (task.provider != "realdebrid")
            continue;
        // Only tasks the user left queued belong to the daemon. A paused row
        // must stay paused, an error row waits for an explicit retry, and a
        // completed download-only row must not be installed behind the user's
        // back.
        if (task.status != "queued" && task.status != "downloading" &&
            task.status != "fetching" && task.status != "checking" &&
            task.status != "verifying" && task.status != "installing" &&
            task.status != "committing")
            continue;
        if (!task.mode.empty() && task.mode != "install")
            continue;
        tasks.push_back(std::move(task));
    }

    if (tasks.empty()) {
        error = "pipensx queue has no pending Real-Debrid tasks.";
        return false;
    }
    return true;
}

} // namespace pipensx::bg
