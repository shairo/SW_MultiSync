#pragma once
// Shared test-side readers for the real and simulated configuration/IPC replies.
#include "../../src/common/json.h"
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

namespace test_config {
inline bool ok(const std::string& response) {
    bool value = false; json::get_bool(response.c_str(), "ok", value); return value;
}
inline double number(const char* object, const char* key, double fallback = -1) {
    double value = fallback; if (object) json::get_num(object, key, value); return value;
}
inline double value(const std::string& response, const char* key) {
    return number(json::find_value(response.c_str(), "config"), key);
}
inline std::string plugin_item(const std::string& status, const char* id) {
    std::string found;
    const char* plugins = json::find_value(status.c_str(), "plugins");
    if (!plugins) return found;
    json::for_each_elem(plugins, [&](const char* p) {
        size_t n = 0; if (!json::value_span(p, std::strlen(p), n)) return;
        std::string item(p, n), itemId; json::get_str(item.c_str(), "id", itemId);
        if (itemId == id && found.empty()) found = item;
    });
    return found;
}
template<class Path> std::string read(const Path& path) {
    std::ifstream file(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}
template<class Path> bool write(const Path& path, const std::string& bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(bytes.data(), (std::streamsize)bytes.size()); file.close(); return !file.fail();
}
}
