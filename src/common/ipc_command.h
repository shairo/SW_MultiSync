#pragma once
// The wire names are shared. Dispatch and authorization remain the server's responsibility.
#include "json.h"

namespace ipcc {
enum class Command {
    plugin, ping, version, status, stats, peers, vehicles, relay,
    captureStart, captureStop, captureMark, configGet, configSet,
    configReload, configRoot, configSave, hold, release, say, nudge,
    t18, t18Clear, unload
};
struct CommandName { Command command; const char* name; };
inline constexpr CommandName kCommands[] = {
    {Command::ping, "ping"}, {Command::version, "version"}, {Command::status, "status"},
    {Command::stats, "stats.get"}, {Command::peers, "peers.get"}, {Command::vehicles, "vehicles.get"},
    {Command::relay, "relay.set"}, {Command::captureStart, "capture.start"},
    {Command::captureStop, "capture.stop"}, {Command::captureMark, "capture.mark"},
    {Command::configGet, "config.get"}, {Command::configSet, "config.set"},
    {Command::configReload, "config.reload"}, {Command::configRoot, "config.root"},
    {Command::configSave, "config.save"}, {Command::hold, "debug.hold"},
    {Command::release, "debug.release"}, {Command::say, "say"}, {Command::nudge, "debug.nudge"},
    {Command::t18, "debug.t18"}, {Command::t18Clear, "debug.t18.clear"}, {Command::unload, "unload"}
};
inline Command command_for(const std::string& name) {
    for (const auto& entry : kCommands) if (name == entry.name) return entry.command;
    return Command::plugin;
}
inline const char* command_name(Command command) {
    for (const auto& entry : kCommands) if (command == entry.command) return entry.name;
    return nullptr;
}

// Legacy clients use the flat reader for unscoped commands. Scoped requests must additionally
// pass scan_object and the server's ownership checks before any operation is dispatched.
struct Request {
    const std::string& line;
    std::string name;
    Command command = Command::plugin;
    explicit Request(const std::string& input) : line(input) {}
    bool parse_name() {
        if (!json::get_str(line.c_str(), "cmd", name)) return false;
        command = command_for(name); return true;
    }
    bool string(const char* key, std::string& value) const { return json::get_str(line.c_str(), key, value); }
    bool number(const char* key, double& value) const { return json::get_num(line.c_str(), key, value); }
    bool flag(const char* key, bool& value) const { return json::get_bool(line.c_str(), key, value); }
    bool id64(const char* key, uint64_t& value) const { return json::get_u64(line.c_str(), key, value); }
};

struct ConfigSet {
    enum class Form { value, defaults };
    Form form = Form::value;
    std::string plugin, key;
    double value = 0;
    bool valid = false;
    static ConfigSet strict(const std::vector<json::ObjectField>& fields, bool scoped) {
        ConfigSet result;
        auto raw = [&](const char* key) { return json::object_value(fields, key); };
        auto wrapped = [&](const char* key) { const auto* v = raw(key); return v ? "{\"v\":" + *v + "}" : std::string(); };
        std::string command;
        if (fields.size() != (scoped ? 7u : 3u) ||
            !json::get_str(wrapped("cmd").c_str(), "v", command) || command != "config.set") return result;
        if (scoped && (!raw("id") || !raw("expectedInstance") || !raw("expectedPlugin") || !raw("expectedPluginVersion")))
            return result;
        if (raw("plugin") && raw("defaults") && *raw("defaults") == "true" && !raw("key") && !raw("value")) {
            result.form = Form::defaults;
            result.valid = json::get_str(wrapped("plugin").c_str(), "v", result.plugin);
        } else if (raw("key") && raw("value") && !raw("plugin") && !raw("defaults")) {
            result.valid = json::get_str(wrapped("key").c_str(), "v", result.key) &&
                json::get_num(wrapped("value").c_str(), "v", result.value) && std::isfinite(result.value);
        }
        return result;
    }
    static ConfigSet parse(const Request& request) {
        ConfigSet result;
        const char* line = request.line.c_str();
        const bool plugin = json::find_value(line, "plugin") != nullptr;
        const bool defaults = json::find_value(line, "defaults") != nullptr;
        const bool key = json::find_value(line, "key") != nullptr;
        const bool value = json::find_value(line, "value") != nullptr;
        if (plugin || defaults) {
            result.form = Form::defaults;
            bool enabled = false;
            result.valid = plugin && defaults && !key && !value &&
                request.string("plugin", result.plugin) && request.flag("defaults", enabled) && enabled;
        } else {
            result.valid = key && value && request.string("key", result.key) && request.number("value", result.value);
        }
        return result;
    }
};

// Extra fields are already serialized JSON members. Values supplied by callers should use JsonW.
inline std::string make_request(const char* name, const std::string& extra = {}) {
    json::JsonW w; w.obj().kv("cmd", name).end();
    if (!extra.empty()) { w.out.pop_back(); w.out += "," + extra + "}"; }
    return w.out;
}
inline std::string make_request(Command command, const std::string& extra = {}) {
    const char* name = command_name(command);
    return name ? make_request(name, extra) : std::string();
}
inline std::string config_value_fields(const std::string& key, double value) {
    json::JsonW w; w.obj().kv("key", key).kv("value", value).end();
    return w.out.substr(1, w.out.size() - 2);
}
inline std::string config_root_request(const std::string& directory) {
    json::JsonW w; w.obj().kv("cmd", command_name(Command::configRoot)).kv("dir", directory).end();
    return w.out;
}
struct Scope {
    std::string id, instance, plugin, version;
    bool enabled = false;
};
inline bool field_string(const std::vector<json::ObjectField>& fields, const char* key, std::string& value) {
    const auto* raw = json::object_value(fields, key);
    if (!raw || raw->empty()) return false;
    json::strict_detail::Parser parser(raw->data(), raw->size());
    std::string decoded;
    if (!parser.string(&decoded) || parser.p != parser.end || decoded.find('\0') != std::string::npos) return false;
    value = std::move(decoded); return true;
}
// Append a string to an object already validated by scan_object.
inline void append_string(std::string& out, bool& hasFields, const char* key, const std::string& value) {
    if (hasFields) out += ',';
    hasFields = true;
    out += '"'; out += key; out += "\":\""; json::escape_into(out, value.c_str()); out += '"';
}
inline bool read_scope(const std::string& line, Scope& scope, std::vector<json::ObjectField>& fields) {
    if (!json::scan_object(line, fields)) {
        scope.enabled = json::find_value(line.c_str(), "expectedInstance") ||
            json::find_value(line.c_str(), "expectedPlugin") || json::find_value(line.c_str(), "expectedPluginVersion");
        return !scope.enabled;
    }
    scope.enabled = json::object_value(fields, "expectedInstance") || json::object_value(fields, "expectedPlugin") ||
        json::object_value(fields, "expectedPluginVersion");
    return !scope.enabled || (field_string(fields, "id", scope.id) && !scope.id.empty() && scope.id.size() <= 128 &&
        field_string(fields, "expectedInstance", scope.instance) && !scope.instance.empty() &&
        field_string(fields, "expectedPlugin", scope.plugin) && !scope.plugin.empty() &&
        field_string(fields, "expectedPluginVersion", scope.version) && !scope.version.empty());
}
// Caller first validates the object and verifies command ownership. Reject reserved fields here
// as well so an extension cannot override the host's scope.
inline std::string with_scope(const std::string& line, const std::vector<json::ObjectField>& fields, const Scope& scope) {
    // fields must be the successful scan_object result for line.
    if (line.empty()) return {};
    for (const auto& field : fields)
        if (field.name == "id" || field.name == "expectedInstance" ||
            field.name == "expectedPlugin" || field.name == "expectedPluginVersion") return {};
    size_t end = line.find_last_not_of(" \t\r\n");
    std::string out = line.substr(0, end);
    bool hasFields = !fields.empty();
    append_string(out, hasFields, "id", scope.id); append_string(out, hasFields, "expectedInstance", scope.instance);
    append_string(out, hasFields, "expectedPlugin", scope.plugin); append_string(out, hasFields, "expectedPluginVersion", scope.version);
    out += '}'; return out;
}
inline bool correlate_reply(const std::string& reply, const Scope& scope, std::string& out) {
    std::vector<json::ObjectField> fields;
    if (!json::scan_object(reply, fields)) return false;
    std::string value;
    bool hasId = json::object_value(fields, "id") != nullptr, hasInstance = json::object_value(fields, "instance") != nullptr;
    if ((hasId && (!field_string(fields, "id", value) || value != scope.id)) ||
        (hasInstance && (!field_string(fields, "instance", value) || value != scope.instance))) return false;
    out = reply.substr(0, reply.find_last_not_of(" \t\r\n"));
    bool hasFields = !fields.empty();
    if (!hasId) append_string(out, hasFields, "id", scope.id);
    if (!hasInstance) append_string(out, hasFields, "instance", scope.instance);
    out += '}'; return true;
}
inline bool matches_scope_reply(const std::string& reply, const std::string& id, const std::string& instance) {
    std::vector<json::ObjectField> fields;
    std::string actualId, actualInstance;
    return json::scan_object(reply, fields) && field_string(fields, "id", actualId) &&
        field_string(fields, "instance", actualInstance) && actualId == id && actualInstance == instance;
}
} // namespace ipcc
