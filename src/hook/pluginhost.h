// Shared server ABI host for the DLL and offline replay tools. DLL discovery lives in pluginloader.h.
#pragma once
#include <windows.h>
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cmath>
#include <climits>
#include <string>
#include <functional>
#include <vector>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include "../pluginapi/swplugin.h"
#include "../common/json.h"
#include "config.h"
#include "pluginconfig.h"
#include "relay18.h"

namespace pluginhost {

enum class Phase { none, init, game, ipc, config, status, shutdown, visit };
// Internal load result (not an ABI value): the plug-in's swplugin_config_table differs from what its init registered.
constexpr SwResult kConfigTableMismatch = -1000;
struct Slot;
struct Host;
struct ApiContext { Host* host = nullptr; Slot* slot = nullptr; };
struct Version { uint32_t major = 0, minor = 0, patch = 0; };
struct Dependency {
    std::string id;
    Version minimum;
    bool optional = false, resolved = false;
    std::string reasonCode, actualVersion;
};
struct Metadata {
    std::string id, name, versionText, file;
    Version version;
    uint32_t requiredMajor = 0, requiredMinor = 0;
    uint64_t requiredCapabilities = 0;
    std::vector<Dependency> dependencies;
};
struct ConfigValue {
    uint32_t type = 0, flags = 0;
    std::string key, label, help;
    double def = 0, min = 0, max = 0, value = 0;
};
// The registered settings must equal the table swplugin_config_table exported, item by item and in order.
inline bool same_table(const std::vector<ConfigValue>& registered, const std::vector<pluginconfig::Spec>& expected) {
    if (registered.size() != expected.size()) return false;
    for (size_t i = 0; i < registered.size(); ++i) {
        const ConfigValue& r = registered[i];
        pluginconfig::Spec s; s.key = r.key; s.label = r.label; s.help = r.help; s.type = r.type; s.flags = r.flags;
        s.def = r.def; s.min = r.min; s.max = r.max;
        if (!pluginconfig::same_spec(s, expected[i])) return false;
    }
    return true;
}
struct Interface {
    std::string name;
    Version version;
    uint32_t bytes = 0;
    const void* table = nullptr;
    void* context = nullptr;
};
struct Slot {
    ApiContext ctx{};
    SwHostApi hostApi{};
    SwPluginApi api{};
    Metadata meta;
    uint32_t owner = 0, generation = 1;
    bool initialized = false, active = false, initializing = false, registrationError = false;
    bool callbackFailed = false, shutdownCalled = false, configReady = false, quarantined = false;
    std::string state = "failed", reasonCode, error;
    std::string configState = "missing", configMessage;
    std::vector<std::string> commands;
    std::vector<ConfigValue> configs;
    std::vector<std::string> rows;
    std::unordered_set<std::string> rowSet;
    std::unordered_map<std::string, std::string> rowLabels;
    std::vector<Dependency> dependencies;
    std::vector<Interface> interfaces;
};
struct StatusOutput { std::string data = "{}"; std::unordered_map<std::string, std::string> rowValues; bool valid = true; };

inline std::string version_text(const Version& v) {
    return std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch);
}
inline int compare_version(const Version& a, const Version& b) {
    if (a.major != b.major) return a.major < b.major ? -1 : 1;
    if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
    if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;
    return 0;
}

} // namespace pluginhost

struct SwWriteSink {
    pluginhost::Host* host = nullptr;
    pluginhost::Slot* slot = nullptr;
    bool status = false, invalid = false;
    json::JsonW fields;
    std::unordered_set<std::string> names;
    std::unordered_map<std::string, std::string> rowValues;
    size_t written = 0;
    SwWriteSink() { fields.obj(); }
    std::string finish() { fields.end(); return fields.out; }
};

namespace pluginhost {

struct Host {
    relay18::State& relay;
    SwWorldTick world{};
    SwHostApi api{};
    std::vector<std::unique_ptr<Slot>> slots; // successful initialization order; failed candidates live in Manager
    std::unordered_map<std::string, Slot*> commands;
    std::unordered_map<std::string, std::pair<Slot*, size_t>> configs;
    std::unordered_map<std::string, Slot*> interfaceOwners;
    void (*logger)(uint32_t, const char*) = nullptr;
    uint32_t nextOwner = 1;
    int callbackDepth = 0;

    explicit Host(relay18::State& r, void (*logfn)(uint32_t, const char*) = nullptr) : relay(r), logger(logfn) {
        world.size = sizeof world;
        api.size = sizeof api; api.abi_major = SWPLUGIN_ABI_MAJOR; api.abi_minor = SWPLUGIN_ABI_MINOR;
        api.capabilities = SWPLUGIN_CAP_EXTERNAL | SWPLUGIN_CAP_APPEARANCE; api.host_context = this;
        api.register_command = register_command; api.register_config = register_config;
        api.register_status_row = register_status_row; api.get_world_tick = get_world_tick;
        api.get_vehicle = get_vehicle; api.get_external_counters = get_external_counters;
        api.log = log; api.put_external = put_external; api.drop_external = drop_external;
        api.drop_all_external = drop_all_external; api.set_appearance = set_appearance;
        api.put_body_pose = put_body_pose; api.clear_body_pose = clear_body_pose;
        api.write_field = write_field; api.write_row = write_row; api.get_config = get_config;
        api.register_interface = register_interface; api.with_interface = with_interface;
    }
    ~Host() { shutdown_all(); }

    void set_world_tick(uint32_t tick, bool known = true, uint64_t generation = 1) {
        world.known = known ? 1u : 0u; world.tick = known ? tick : 0; world.generation = generation;
        appearance::set_world(relay.appearances, tick, known, generation);
    }

    // expected: the table the DLL exported without starting it (swplugin_config_table); null only in tests that
    // skip the table. The load fails with kConfigTableMismatch when the registration differs from it.
    SwResult load(const Metadata& meta, SwPluginInit init, const std::wstring& configPath,
                  const std::vector<pluginconfig::Spec>* expected = nullptr) {
        if (!init || slots.size() >= SWPLUGIN_MAX_PLUGINS || nextOwner > SWPLUGIN_MAX_PLUGINS) return SWPLUGIN_E_LIMIT;
        const uint64_t available = SWPLUGIN_CAP_EXTERNAL |
            (meta.requiredMinor >= 1 ? SWPLUGIN_CAP_APPEARANCE : 0);
        if (meta.requiredMajor != SWPLUGIN_ABI_MAJOR || meta.requiredMinor > SWPLUGIN_ABI_MINOR ||
            (meta.requiredCapabilities & ~available) != 0) return SWPLUGIN_E_ABI;
        std::unique_ptr<Slot> ptr(new Slot()); Slot& s = *ptr;
        s.meta = meta; s.dependencies = meta.dependencies; s.owner = nextOwner; s.ctx = { this, &s };
        s.hostApi = api; s.hostApi.host_context = this; s.hostApi.capabilities = available;
        s.api.size = sizeof s.api;
        Execution previous = current; current = { this, &s, Phase::init };
        SwResult rc = SWPLUGIN_E_INTERNAL;
        try { rc = init(&s.hostApi, &s.api); } catch (...) { rc = SWPLUGIN_E_INTERNAL; }
        current = previous;
        if (rc != SWPLUGIN_OK) return rc;
        s.initialized = true;
        if (s.api.size < offsetof(SwPluginApi, shutdown) + sizeof(s.api.shutdown) || s.api.size > sizeof(SwPluginApi)) {
            call_shutdown(s); return SWPLUGIN_E_ABI;
        }
        SwPluginApi apiCopy{}; memcpy(&apiCopy, &s.api, s.api.size); s.api = apiCopy;
        if (s.api.reserved != 0 || !s.api.shutdown ||
            (s.commands.size() && !s.api.on_ipc) || s.registrationError) {
            SwResult bad = s.registrationError ? SWPLUGIN_E_INVALID : SWPLUGIN_E_ABI;
            call_shutdown(s); return bad;
        }
        if (expected && !same_table(s.configs, *expected)) { call_shutdown(s); return kConfigTableMismatch; }
        if (slots.size() >= SWPLUGIN_MAX_PLUGINS) { call_shutdown(s); return SWPLUGIN_E_LIMIT; }
        for (const auto& q : slots) if (q->meta.id == s.meta.id) { call_shutdown(s); return SWPLUGIN_E_CONFLICT; }
        for (const std::string& command : s.commands) {
            if (commands.count(command) || reserved_command(command)) { call_shutdown(s); return SWPLUGIN_E_CONFLICT; }
        }
        for (const ConfigValue& c : s.configs) {
            std::string full = s.meta.id + "." + c.key;
            if (configs.count(full) || commands.count(full) || config::find_field(full.c_str())) {
                call_shutdown(s); return SWPLUGIN_E_CONFLICT;
            }
        }
        for (const Interface& i : s.interfaces) if (interfaceOwners.count(s.meta.id + "\n" + i.name)) {
            call_shutdown(s); return SWPLUGIN_E_CONFLICT;
        }

        s.initializing = true;
        s.configState = "missing"; s.configMessage = pluginconfig::state_message(pluginconfig::State::missing);
        std::vector<pluginconfig::Field> fields = config_fields(s);
        pluginconfig::Document doc = pluginconfig::read(configPath, fields);
        if (doc.state == pluginconfig::State::ok) {
            for (ConfigValue& c : s.configs) {
                auto it = doc.values.find(c.key);
                if (it != doc.values.end()) c.value = it->second;
            }
        } else if (doc.state == pluginconfig::State::invalid || doc.state == pluginconfig::State::io_error) {
            if (logger) logger(SWPLUGIN_LOG_WARNING, ("PLUGIN " + meta.file + ": " + doc.message).c_str());
        }
        s.configState = pluginconfig::state_name(doc.state); s.configMessage = doc.message;
        s.configReady = true;
        if (s.api.on_config) for (ConfigValue& c : s.configs) {
            SwConfigChange change{}; change.size = sizeof change; change.reason = SWPLUGIN_CFG_INITIAL;
            change.key = text(c.key); change.value = c.value;
            if (!invoke(s, Phase::config, [&] { s.api.on_config(s.api.plugin_context, &change); })) break;
        }
        s.initializing = false;
        if (s.callbackFailed || s.registrationError) {
            s.active = false; call_shutdown(s); return SWPLUGIN_E_INTERNAL;
        }
        for (const Dependency& d : s.dependencies) {
            if (d.optional && !d.resolved) continue;
            if (!d.resolved) { s.active = false; call_shutdown(s); return SWPLUGIN_E_NOT_FOUND; }
        }
        s.active = true; s.state = "active"; s.reasonCode.clear(); s.error.clear();
        for (const std::string& command : s.commands) commands[command] = &s;
        for (size_t i = 0; i < s.configs.size(); ++i) configs[s.meta.id + "." + s.configs[i].key] = { &s, i };
        for (const Interface& i : s.interfaces) interfaceOwners[s.meta.id + "\n" + i.name] = &s;
        slots.push_back(std::move(ptr)); ++nextOwner;
        if (logger) logger(SWPLUGIN_LOG_INFO, ("PLUGIN " + meta.file + " active").c_str());
        return SWPLUGIN_OK;
    }

    std::vector<pluginconfig::Field> config_fields(const Slot& s) const {
        std::vector<pluginconfig::Field> fields; fields.reserve(s.configs.size());
        for (const ConfigValue& c : s.configs) fields.push_back({ c.key, c.type, c.def, c.min, c.max });
        return fields;
    }
    std::vector<double> config_values(const Slot& s) const {
        std::vector<double> values; values.reserve(s.configs.size());
        for (const ConfigValue& c : s.configs) values.push_back(c.value);
        return values;
    }
    Slot* find_config_slot(const std::string& fullName, size_t* index = nullptr) const {
        auto it = configs.find(fullName);
        if (it == configs.end() || !it->second.first->active) return nullptr;
        if (index) *index = it->second.second;
        return it->second.first;
    }
    bool validate_value(const ConfigValue& c, double value, double& normalized) const {
        if (!std::isfinite(value) || value < c.min || value > c.max) return false;
        if (c.type == SWPLUGIN_CFG_BOOL) {
            if (value != 0 && value != 1) return false;
            normalized = value;
        } else if (c.type == SWPLUGIN_CFG_I32) {
            if (std::floor(value) != value || value < INT32_MIN || value > INT32_MAX) return false;
            normalized = static_cast<double>(static_cast<int32_t>(value));
        } else if (c.type == SWPLUGIN_CFG_F64) normalized = value;
        else return false;
        return true;
    }
    bool publish_config_values(Slot& s, const std::vector<double>& values, std::vector<size_t>& changed, bool initial = false) {
        if (values.size() != s.configs.size()) return false;
        changed.clear();
        for (size_t i = 0; i < values.size(); ++i) {
            double v = 0; if (!validate_value(s.configs[i], values[i], v)) return false;
            if (initial || s.configs[i].value != v) changed.push_back(i);
        }
        for (size_t i = 0; i < values.size(); ++i) {
            double v = 0; validate_value(s.configs[i], values[i], v); s.configs[i].value = v;
        }
        if (!changed.empty()) ++s.generation;
        return true;
    }
    bool notify_config_changes(Slot& s, const std::vector<size_t>& changed, uint32_t reason) {
        for (size_t i : changed) {
            if (!s.api.on_config) continue;
            SwConfigChange change{}; change.size = sizeof change; change.reason = reason;
            change.key = text(s.configs[i].key); change.value = s.configs[i].value;
            if (!invoke(s, Phase::config, [&] { s.api.on_config(s.api.plugin_context, &change); })) break;
        }
        return !s.callbackFailed;
    }
    bool apply_config_values(Slot& s, const std::vector<double>& values, uint32_t reason, bool initial = false) {
        std::vector<size_t> changed;
        return publish_config_values(s, values, changed, initial) && notify_config_changes(s, changed, reason);
    }
    SwResult set_config(const std::string& fullName, double value, uint32_t reason = SWPLUGIN_CFG_SET) {
        size_t index = 0; Slot* s = find_config_slot(fullName, &index);
        if (!s) return SWPLUGIN_E_NOT_FOUND;
        if (reason != SWPLUGIN_CFG_SET && reason != SWPLUGIN_CFG_RELOAD && reason != SWPLUGIN_CFG_INITIAL) return SWPLUGIN_E_INVALID;
        double normalized = 0; if (!validate_value(s->configs[index], value, normalized)) return SWPLUGIN_E_INVALID;
        if (s->configs[index].value == normalized && reason != SWPLUGIN_CFG_INITIAL) return SWPLUGIN_OK;
        std::vector<double> values = config_values(*s); values[index] = normalized;
        return apply_config_values(*s, values, reason) ? SWPLUGIN_OK : SWPLUGIN_E_INTERNAL;
    }
    bool has_command(const std::string& name) const { auto it = commands.find(name); return it != commands.end() && it->second->active; }
    double config_value(const std::string& fullName, double fallback = 0) const {
        size_t index = 0; Slot* s = find_config_slot(fullName, &index); return s ? s->configs[index].value : fallback;
    }

    SwResult dispatch_game_pose(const SwGamePose& pose) {
        dispatch([&](Slot& s) { if (s.api.on_game_pose) invoke(s, Phase::game, [&] { s.api.on_game_pose(s.api.plugin_context, &pose); }); });
        return SWPLUGIN_OK;
    }
    SwResult dispatch_game_poses(uint64_t peer, uint32_t tick, const uint8_t* body, int bodyBytes,
                                 const rec::Entry18* entries, int count) {
        for (int i = 0; i < count; ++i) {
            const rec::Entry18& e = entries[i]; int off = rec::t18_body_off(e, e.heavy);
            if (off < 0 || off + 40 > bodyBytes) continue;
            SwGamePose p{}; p.size = sizeof p; p.vehicle_id = e.vehicleId; p.peer_id = peer; p.tick = tick;
            p.x_ticks = e.gap; p.body_count = e.bodyCount; p.heavy_index = e.heavy; p.flag = e.flag;
            p.idle = e.gap >= 1 && e.gap <= 720 ? 0 : 1;
            memcpy(p.native_q, body + off, sizeof p.native_q); memcpy(p.position_m, body + off + 16, sizeof p.position_m);
            dispatch_game_pose(p);
        }
        return SWPLUGIN_OK;
    }
    SwResult dispatch_removed(const SwVehicleRemoved& event) {
        if (event.scope == SWPLUGIN_REMOVE_WORLD) appearance::remove_world_vehicle(relay.appearances, event.vehicle_id);
        else appearance::remove_peer_vehicle(relay.appearances, event.peer_id, event.vehicle_id);
        dispatch([&](Slot& s) { if (s.api.on_vehicle_removed) invoke(s, Phase::game, [&] { s.api.on_vehicle_removed(s.api.plugin_context, &event); }); });
        return SWPLUGIN_OK;
    }
    SwResult dispatch_reset(const SwWorldReset& event) {
        appearance::reset_world(relay.appearances, event.generation);
        world = SwWorldTick{}; world.size = sizeof world; world.generation = event.generation;
        dispatch([&](Slot& s) { if (s.api.on_world_reset) invoke(s, Phase::game, [&] { s.api.on_world_reset(s.api.plugin_context, &event); }); });
        return SWPLUGIN_OK;
    }
    SwResult dispatch_tick(const SwWorldTick& event) {
        world = event;
        appearance::set_world(relay.appearances, event.tick, event.known != 0, event.generation);
        if (event.known) appearance::expire(relay.appearances, event.tick, event.generation);
        dispatch([&](Slot& s) { if (s.api.on_tick) invoke(s, Phase::game, [&] { s.api.on_tick(s.api.plugin_context, &event); }); });
        return SWPLUGIN_OK;
    }

    std::string ipc(const char* line) {
        std::string requestId; bool haveId = json::get_str(line, "id", requestId);
        auto reply = [&](bool ok, const std::string& fields, const char* error = nullptr) {
            json::JsonW w; w.obj().kvb("ok", ok); if (haveId) w.kv("id", requestId);
            if (error) w.kv("error", error);
            if (fields.size() > 2) w.out += "," + fields.substr(1, fields.size() - 2);
            w.end(); return w.out;
        };
        std::string command;
        if (!json::get_str(line, "cmd", command)) return reply(false, "{}", "missing cmd");
        auto it = commands.find(command);
        if (it == commands.end() || !it->second->active) return reply(false, "{}", "unknown command");
        Slot& s = *it->second;
        SwWriteSink sink; sink.host = this; sink.slot = &s;
        SwIpcRequest req{}; req.size = sizeof req; req.command = text(command);
        std::string copy = line ? line : ""; req.line = text(copy); req.reply = &sink;
        SwResult rc = SWPLUGIN_E_INTERNAL;
        if (s.api.on_ipc) invoke(s, Phase::ipc, [&] { rc = s.api.on_ipc(s.api.plugin_context, &req); });
        if (sink.invalid) return reply(false, "{}", "invalid plugin reply");
        std::string fields = sink.finish();
        if (fields.size() > SWPLUGIN_MAX_IPC_BYTES) return reply(false, "{}", "plugin reply too large");
        if (!s.active) return reply(false, "{}", "plugin disabled");
        // a plug-in that wrote its own "error" keeps it as the only one (a second key would hide it from readers)
        bool ownError = json::find_value(fields.c_str(), "error") != nullptr;
        return reply(rc == SWPLUGIN_OK, fields, rc == SWPLUGIN_OK || ownError ? nullptr : "plugin command failed");
    }

    StatusOutput status(Slot& s) {
        StatusOutput result;
        if (!s.active || !s.api.on_status) return result;
        SwWriteSink sink; sink.host = this; sink.slot = &s; sink.status = true;
        invoke(s, Phase::status, [&] { s.api.on_status(s.api.plugin_context, &sink); });
        drain_quarantine();
        if (!s.active || sink.invalid) { result.valid = false; return result; }
        result.data = sink.finish(); result.rowValues = std::move(sink.rowValues);
        return result;
    }

    void write_status_items(json::JsonW& w) {
        w.key("plugins").arr();
        for (auto& p : slots) if (p->active) write_slot(w, *p, true);
        for (auto& p : slots) if (!p->active && p->state == "disabled") write_slot(w, *p, false);
    }

    void write_config(json::JsonW& w) const {
        w.key("config").obj();
        for (const config::CfgField& f : config::kCfgFields) w.kv(f.name, config::get_cfg(f));
        for (const auto& p : slots) if (p->active) for (const ConfigValue& c : p->configs)
            w.kv((p->meta.id + "." + c.key).c_str(), c.value);
        w.end();
    }
    void write_config_fields(json::JsonW& w) const {
        w.key("fields").arr();
        for (const config::CfgField& f : config::kCfgFields)
            w.obj().kv("name", f.name).kv("type", f.isInt ? "int" : "double")
             .kvb("startupOnly", f.startupOnly).kv("default", config::default_cfg(f)).kv("help", f.helpJa).end();
        for (const auto& p : slots) if (p->active) for (const ConfigValue& c : p->configs) {
            const char* type = c.type == SWPLUGIN_CFG_BOOL ? "bool" : c.type == SWPLUGIN_CFG_I32 ? "int" : "double";
            w.obj().kv("plugin", p->meta.id).kv("name", p->meta.id + "." + c.key).kv("type", type)
             .kv("default", c.def).kv("min", c.min).kv("max", c.max)
             .kv("label", c.label).kv("help", c.help).kvb("gui", (c.flags & SWPLUGIN_CFG_SHOW) != 0)
             .kvb("startupOnly", false).end();
        }
        w.end();
    }

    void shutdown_all() {
        for (auto it = slots.rbegin(); it != slots.rend(); ++it) {
            Slot& s = **it;
            if (s.initialized && !s.shutdownCalled) {
                relay18::drop_all_external(relay, s.owner); appearance::drop_owner(relay.appearances, s.owner);
                s.active = false; call_shutdown(s);
            }
        }
        commands.clear(); configs.clear(); interfaceOwners.clear();
    }

private:
    struct Execution { Host* host = nullptr; Slot* slot = nullptr; Phase phase = Phase::none; };
    inline static thread_local Execution current{};
    static SwText text(const std::string& s) { return SwText{ sizeof(SwText), (uint32_t)s.size(), s.data() }; }
    static bool valid_utf8(const std::string& s) { return pluginconfig::valid_utf8(s); }
    static bool read_text(const SwText* t, uint32_t maxBytes, std::string& out, bool allowEmpty = false) {
        if (!t || t->size < sizeof(SwText) || t->bytes > maxBytes || (!allowEmpty && !t->bytes) ||
            (t->bytes && !t->data) || (t->bytes && memchr(t->data, 0, t->bytes))) return false;
        out.assign(t->data ? t->data : "", t->bytes); return valid_utf8(out);
    }
    static bool valid_id(const std::string& s) { return pluginconfig::valid_id(s); }
    static bool valid_key(const std::string& s) { return pluginconfig::valid_key(s); }
    static bool valid_command(const std::string& s) {
        if (s.empty() || s.size() > 63) return false;
        size_t at = 0;
        while (at < s.size()) {
            size_t end = s.find('.', at); if (end == std::string::npos) end = s.size();
            if (!valid_key(s.substr(at, end - at))) return false;
            at = end + 1;
        }
        return s.back() != '.';
    }
    static bool valid_version(const SwVersion& s, Version& out) {
        if (s.size < sizeof(SwVersion)) return false;
        out = { s.major, s.minor, s.patch }; return true;
    }
    static bool reserved_command(const std::string& s) {
        static const char* names[] = { "ping", "version", "status", "stats.get", "peers.get", "vehicles.get",
            "relay.set", "capture.start", "capture.stop", "capture.mark", "config.get", "config.set",
            "config.reload", "config.save", "say", "debug.hold", "debug.release", "debug.nudge",
            "debug.t18", "debug.t18.clear", "unload" };
        for (const char* n : names) if (s == n) return true;
        return false;
    }
    static ApiContext* context(void* p, Phase required, SwResult& result) {
        Host* h = static_cast<Host*>(p);
        if (!h || current.host != h || !current.slot || current.phase == Phase::none || current.phase == Phase::visit) {
            result = SWPLUGIN_E_PHASE; return nullptr;
        }
        if (required != Phase::none && current.phase != required) { result = SWPLUGIN_E_PHASE; return nullptr; }
        Slot* s = current.slot;
        if (!s->active && !s->initializing && current.phase != Phase::init && current.phase != Phase::shutdown) {
            result = SWPLUGIN_E_PHASE; return nullptr;
        }
        result = SWPLUGIN_OK; return &s->ctx;
    }
    bool allowed_external_change() const { return current.phase == Phase::game || current.phase == Phase::ipc; }
    bool allowed_drop() const { return allowed_external_change() || current.phase == Phase::config; }

    void dispatch(const std::function<void(Slot&)>& fn) {
        for (auto& p : slots) if (p->active) fn(*p);
        drain_quarantine();
    }
    template<class F> bool invoke(Slot& s, Phase phase, F fn) {
        Execution previous = current; current = { this, &s, phase }; ++callbackDepth;
        bool ok = true;
        try { fn(); } catch (...) { ok = false; mark_failure(s); }
        current = previous; --callbackDepth;
        if (callbackDepth == 0) drain_quarantine();
        return ok;
    }
    void mark_failure(Slot& failed) {
        if (failed.initializing) { failed.callbackFailed = true; failed.state = "failed"; failed.reasonCode = "init_failed"; failed.error = "plugin callback failed during initial configuration"; return; }
        if (!failed.active) return;
        std::unordered_set<std::string> affectedIds; affectedIds.insert(failed.meta.id);
        bool changed = true;
        while (changed) {
            changed = false;
            for (auto& p : slots) if (p->active && !affectedIds.count(p->meta.id)) {
                for (const Dependency& d : p->dependencies) if (d.resolved) {
                    if (affectedIds.count(d.id)) { affectedIds.insert(p->meta.id); changed = true; break; }
                }
            }
        }
        for (auto& p : slots) if (affectedIds.count(p->meta.id)) {
            Slot& s = *p; if (!s.active) continue;
            s.active = false; s.quarantined = true; s.state = "disabled";
            s.callbackFailed = true;
            if (&s == &failed) { s.reasonCode = "callback_failed"; s.error = "plugin callback threw an exception"; }
            else { s.reasonCode = "dependency_failed"; s.error = "a required provider was disabled"; }
            for (const std::string& c : s.commands) commands.erase(c);
            for (auto it = configs.begin(); it != configs.end();) { if (it->second.first == &s) it = configs.erase(it); else ++it; }
            relay18::drop_all_external(relay, s.owner); appearance::drop_owner(relay.appearances, s.owner);
        }
        if (logger) logger(SWPLUGIN_LOG_ERROR, ("PLUGIN " + failed.meta.id + " callback failed; dependent plugins disabled").c_str());
    }
    void drain_quarantine() {
        if (callbackDepth != 0) return;
        for (auto it = slots.rbegin(); it != slots.rend(); ++it) {
            Slot& s = **it; if (s.quarantined && s.initialized && !s.shutdownCalled) call_shutdown(s);
        }
    }
    void call_shutdown(Slot& s) {
        if (!s.initialized || s.shutdownCalled || !s.api.shutdown) return;
        s.shutdownCalled = true;
        Execution previous = current; current = { this, &s, Phase::shutdown };
        try { s.api.shutdown(s.api.plugin_context); } catch (...) {}
        current = previous; s.initialized = false; s.quarantined = false;
    }

    void write_dependencies(json::JsonW& w, const Slot& s) const {
        w.key("dependencies").arr();
        for (const Dependency& d : s.dependencies) {
            w.obj().kv("id", d.id).kv("minimumVersion", version_text(d.minimum)).kvb("optional", d.optional)
             .kvb("resolved", d.resolved).kv("reasonCode", d.reasonCode);
            if (!d.actualVersion.empty()) w.kv("actualVersion", d.actualVersion);
            w.end();
        }
        w.end();
    }
    void write_slot(json::JsonW& w, Slot& s, bool includeData) {
        StatusOutput q; if (includeData) q = status(s);
        w.obj().kv("file", s.meta.file).kv("id", s.meta.id).kv("name", s.meta.name)
         .kv("version", s.meta.versionText).kv("abiMajor", s.meta.requiredMajor).kv("abiMinor", s.meta.requiredMinor)
         .kv("state", s.state);
        if (!s.reasonCode.empty()) w.kv("reasonCode", s.reasonCode);
        if (!s.error.empty()) w.kv("error", s.error);
        if (includeData && s.active && q.valid) {
            w.key("commands").arr(); for (const std::string& c : s.commands) w.str(c); w.end();
            w.key("rows").arr();
            for (const std::string& key : s.rows) {
                w.obj().kv("key", key).kv("label", s.rowLabels[key]);
                auto val = q.rowValues.find(key); if (val != q.rowValues.end()) w.kv("value", val->second);
                w.end();
            }
            w.end().key("data").raw(q.data);
            w.key("configFile").obj().kv("state", s.configState).kv("message", s.configMessage).end();
        } else if (!s.configState.empty()) {
            w.key("configFile").obj().kv("state", s.configState).kv("message", s.configMessage).end();
        }
        write_dependencies(w, s);
        for (const Dependency& d : s.dependencies) if (!d.reasonCode.empty() && !d.optional) {
            w.kv("reasonDependency", d.id); break;
        }
        w.end();
    }

    static SwResult SWPLUGIN_CALL register_command(void* p, const SwText* t) {
        SwResult rc; ApiContext* c = context(p, Phase::init, rc); if (!c) return rc;
        std::string name; if (!read_text(t, 63, name) || !valid_command(name)) { c->slot->registrationError = true; return SWPLUGIN_E_INVALID; }
        if (reserved_command(name)) { c->slot->registrationError = true; return SWPLUGIN_E_CONFLICT; }
        if (c->slot->commands.size() >= SWPLUGIN_MAX_COMMANDS) { c->slot->registrationError = true; return SWPLUGIN_E_LIMIT; }
        if (std::find(c->slot->commands.begin(), c->slot->commands.end(), name) != c->slot->commands.end()) {
            c->slot->registrationError = true; return SWPLUGIN_E_CONFLICT;
        }
        c->slot->commands.push_back(name); return SWPLUGIN_OK;
    }
    static SwResult SWPLUGIN_CALL register_config(void* p, const SwConfigDef* d) {
        SwResult rc; ApiContext* c = context(p, Phase::init, rc); if (!c) return rc;
        if (c->slot->configs.size() >= SWPLUGIN_MAX_CONFIG_KEYS) { c->slot->registrationError = true; return SWPLUGIN_E_LIMIT; }
        pluginconfig::Spec spec; std::string error;
        if (!pluginconfig::read_spec(d, spec, error)) { c->slot->registrationError = true; return SWPLUGIN_E_INVALID; }
        ConfigValue v; v.type = spec.type; v.flags = spec.flags; v.def = spec.def; v.min = spec.min; v.max = spec.max;
        v.key = spec.key; v.label = spec.label; v.help = spec.help;
        for (const ConfigValue& old : c->slot->configs) if (old.key == v.key) {
            c->slot->registrationError = true; return SWPLUGIN_E_CONFLICT;
        }
        v.value = v.def; c->slot->configs.push_back(std::move(v)); return SWPLUGIN_OK;
    }
    static SwResult SWPLUGIN_CALL register_status_row(void* p, const SwStatusRow* d) {
        SwResult rc; ApiContext* c = context(p, Phase::init, rc); if (!c) return rc;
        if (!d || d->size < sizeof(SwStatusRow) || d->reserved || c->slot->rows.size() >= SWPLUGIN_MAX_STATUS_ROWS) {
            c->slot->registrationError = true; return d && c->slot->rows.size() >= SWPLUGIN_MAX_STATUS_ROWS ? SWPLUGIN_E_LIMIT : SWPLUGIN_E_INVALID;
        }
        std::string key, label;
        if (!read_text(&d->key, 63, key) || !valid_key(key) || !read_text(&d->label, 128, label) || label.empty() ||
            c->slot->rowSet.count(key)) { c->slot->registrationError = true; return SWPLUGIN_E_INVALID; }
        c->slot->rows.push_back(key); c->slot->rowSet.insert(key); c->slot->rowLabels[key] = label; return SWPLUGIN_OK;
    }
    static SwResult SWPLUGIN_CALL register_interface(void* p, const SwInterfaceDef* d) {
        SwResult rc; ApiContext* c = context(p, Phase::init, rc); if (!c) return rc;
        if (!d || d->size < sizeof(SwInterfaceDef) || d->table_bytes < sizeof(uint32_t) ||
            d->table_bytes > SWPLUGIN_MAX_INTERFACE_BYTES || !d->table ||
            *reinterpret_cast<const uint32_t*>(d->table) != d->table_bytes || c->slot->interfaces.size() >= SWPLUGIN_MAX_INTERFACES) {
            c->slot->registrationError = true; return SWPLUGIN_E_INVALID;
        }
        Version v{}; std::string name;
        if (!valid_version(d->version, v) || !read_text(&d->name, 63, name) || !valid_command(name)) {
            c->slot->registrationError = true; return SWPLUGIN_E_INVALID;
        }
        for (const Interface& old : c->slot->interfaces) if (old.name == name) { c->slot->registrationError = true; return SWPLUGIN_E_CONFLICT; }
        c->slot->interfaces.push_back({ name, v, d->table_bytes, d->table, d->provider_context }); return SWPLUGIN_OK;
    }
    static SwResult SWPLUGIN_CALL get_world_tick(void* p, SwWorldTick* out) {
        SwResult rc; ApiContext* c = context(p, Phase::none, rc); if (!c) return rc;
        if (!out || out->size < sizeof(SwWorldTick)) return SWPLUGIN_E_INVALID;
        *out = c->host->world; return SWPLUGIN_OK;
    }
    static SwResult SWPLUGIN_CALL get_vehicle(void* p, uint32_t vid, SwVehicleInfo* out) {
        SwResult rc; ApiContext* c = context(p, Phase::none, rc); if (!c) return rc;
        if (!out || out->size < sizeof(SwVehicleInfo)) return SWPLUGIN_E_INVALID;
        memset(out, 0, sizeof *out); out->size = sizeof *out;
        auto it = c->host->relay.srcs.find(vid); if (it == c->host->relay.srcs.end() || !it->second.hasNative) return SWPLUGIN_E_NOT_FOUND;
        const relay18::Src& s = it->second; out->vehicle_id = vid; out->has_template = !s.idle && s.hist.n > 0 && !s.hist.tmpl.empty();
        out->idle = s.idle ? 1u : 0u; out->native_tick = s.nativeTick; out->body_count = s.nativeBodyCount; out->heavy_index = s.nativeHeavy;
        return SWPLUGIN_OK;
    }
    static SwResult SWPLUGIN_CALL get_external_counters(void* p, SwExternalCounters* out) {
        SwResult rc; ApiContext* c = context(p, Phase::none, rc); if (!c) return rc;
        if (!out || out->size < sizeof(SwExternalCounters)) return SWPLUGIN_E_INVALID;
        memset(out, 0, sizeof *out); out->size = sizeof *out;
        const auto& q = c->host->relay.extOwnerCounters[c->slot->owner];
        out->samples = q.samples; out->no_template = q.noTemplate; out->idle = q.idle; out->heavy_not_zero = q.heavyNotZero;
        out->old = q.old; out->dropped = q.dropped; out->gone = q.gone; out->stale = q.stale; out->handback = q.handback;
        out->empty_stops = c->host->relay.cnt.emptyStops; out->sent_entries = q.sentEntries;
        out->last_sent_age_ms = q.lastSentMs ? GetTickCount64() - q.lastSentMs : UINT64_MAX;
        return SWPLUGIN_OK;
    }
    static SwResult SWPLUGIN_CALL log(void* p, uint32_t level, const SwText* msg) {
        SwResult rc; ApiContext* c = context(p, Phase::none, rc); if (!c) return rc;
        std::string value; if (level < SWPLUGIN_LOG_INFO || level > SWPLUGIN_LOG_ERROR || !read_text(msg, 1024, value, true)) return SWPLUGIN_E_INVALID;
        if (c->host->logger) c->host->logger(level, value.c_str()); return SWPLUGIN_OK;
    }
    static SwResult SWPLUGIN_CALL get_config(void* p, const SwText* key, double* out) {
        SwResult rc; ApiContext* c = context(p, Phase::none, rc); if (!c) return rc;
        if (!out || !c->slot->configReady) return SWPLUGIN_E_PHASE;
        std::string name; if (!read_text(key, 63, name)) return SWPLUGIN_E_INVALID;
        for (const ConfigValue& v : c->slot->configs) if (v.key == name) { *out = v.value; return SWPLUGIN_OK; }
        return SWPLUGIN_E_NOT_FOUND;
    }
    static SwResult SWPLUGIN_CALL put_external(void* p, const SwExternalPose* pose) {
        SwResult rc; ApiContext* c = context(p, Phase::none, rc); if (!c) return rc;
        if (!c->host->allowed_external_change()) return SWPLUGIN_E_PHASE;
        if (!pose || pose->size < sizeof(SwExternalPose) || pose->tick == 0 ||
            !std::isfinite(pose->position_m[0]) || !std::isfinite(pose->position_m[1]) || !std::isfinite(pose->position_m[2])) return SWPLUGIN_E_INVALID;
        double qn2 = 0; for (float v : pose->native_q) { if (!std::isfinite(v)) return SWPLUGIN_E_INVALID; qn2 += (double)v * v; }
        if (!std::isfinite(qn2) || fabs(std::sqrt(qn2) - 1.0) > 0.001) return SWPLUGIN_E_INVALID;
        int gap = pose->gap_ticks < 1 ? 1 : pose->gap_ticks > 720 ? 720 : pose->gap_ticks;
        relay18::ExternalResult result = relay18::observe_external(c->host->relay, c->slot->owner, pose->vehicle_id,
            pose->tick, pose->position_m, pose->native_q, gap);
        switch (result) {
        case relay18::kExternalAccepted: return SWPLUGIN_OK;
        case relay18::kExternalNoTemplate: return SWPLUGIN_E_NO_TEMPLATE;
        case relay18::kExternalIdle: return SWPLUGIN_E_IDLE;
        case relay18::kExternalHeavyNotZero: return SWPLUGIN_E_HEAVY_NOT_ZERO;
        case relay18::kExternalOld: return SWPLUGIN_E_OLD;
        case relay18::kExternalConflict: return SWPLUGIN_E_CONFLICT;
        default: return SWPLUGIN_E_INVALID;
        }
    }
    static SwResult SWPLUGIN_CALL drop_external(void* p, uint32_t vid) {
        SwResult rc; ApiContext* c = context(p, Phase::none, rc); if (!c) return rc;
        if (!c->host->allowed_drop()) return SWPLUGIN_E_PHASE;
        relay18::drop_external(c->host->relay, c->slot->owner, vid); return SWPLUGIN_OK;
    }
    static SwResult SWPLUGIN_CALL drop_all_external(void* p) {
        SwResult rc; ApiContext* c = context(p, Phase::none, rc); if (!c) return rc;
        if (!c->host->allowed_drop()) return SWPLUGIN_E_PHASE;
        relay18::drop_all_external(c->host->relay, c->slot->owner); return SWPLUGIN_OK;
    }
    static SwResult SWPLUGIN_CALL set_appearance(void* p, const SwAppearance* value) {
        SwResult rc; ApiContext* c = context(p, Phase::none, rc); if (!c) return rc;
        if (c->slot->meta.requiredMinor == 0)
            return c->host->allowed_external_change() ? SWPLUGIN_E_UNSUPPORTED : SWPLUGIN_E_PHASE;
        if (current.phase != Phase::game && current.phase != Phase::ipc && current.phase != Phase::config)
            return SWPLUGIN_E_PHASE;
        if (current.phase == Phase::config && (!value || value->mode != SWPLUGIN_VIEW_CLEAR)) return SWPLUGIN_E_PHASE;
        return appearance::set_rule(c->host->relay.appearances, c->slot->owner, c->slot->meta.id,
                                    value, current.phase == Phase::config);
    }
    static SwResult SWPLUGIN_CALL put_body_pose(void* p, const SwBodyPose*) {
        SwResult rc; ApiContext* c = context(p, Phase::none, rc); if (!c) return rc;
        return c->host->allowed_external_change() ? SWPLUGIN_E_UNSUPPORTED : SWPLUGIN_E_PHASE;
    }
    static SwResult SWPLUGIN_CALL clear_body_pose(void* p, uint32_t, uint16_t) {
        SwResult rc; ApiContext* c = context(p, Phase::none, rc); if (!c) return rc;
        return c->host->allowed_external_change() ? SWPLUGIN_E_UNSUPPORTED : SWPLUGIN_E_PHASE;
    }
    static SwResult SWPLUGIN_CALL write_field(void* p, SwWriteSink* sink, const SwText* key, const SwValue* v) {
        SwResult rc; ApiContext* c = context(p, Phase::none, rc); if (!c) return rc;
        if (current.phase != Phase::ipc && current.phase != Phase::status) return SWPLUGIN_E_PHASE;
        if (!sink || sink->host != c->host || sink->slot != c->slot || !v) return SWPLUGIN_E_PHASE;
        if (v->size < sizeof(SwValue) || v->reserved != 0) { sink->invalid = true; return SWPLUGIN_E_INVALID; }
        std::string k, textData;
        if (!read_text(key, 63, k) || !valid_key(k) || sink->names.count(k)) { sink->invalid = true; return SWPLUGIN_E_INVALID; }
        switch (v->type) {
        case SWPLUGIN_VALUE_BOOL: if (v->i64 != 0 && v->i64 != 1) { sink->invalid = true; return SWPLUGIN_E_INVALID; } break;
        case SWPLUGIN_VALUE_I64: case SWPLUGIN_VALUE_U64: break;
        case SWPLUGIN_VALUE_F64: if (!std::isfinite(v->f64)) { sink->invalid = true; return SWPLUGIN_E_INVALID; } break;
        case SWPLUGIN_VALUE_TEXT: if (!read_text(&v->text, 512, textData, true)) { sink->invalid = true; return SWPLUGIN_E_INVALID; } break;
        case SWPLUGIN_VALUE_U64_ARRAY: if (v->count > 32 || (v->count && !v->u64_items)) { sink->invalid = true; return SWPLUGIN_E_INVALID; } break;
        default: sink->invalid = true; return SWPLUGIN_E_INVALID;
        }
        json::JsonW one; one.obj(); one.key(k.c_str());
        switch (v->type) {
        case SWPLUGIN_VALUE_BOOL: one.boolean(v->i64 != 0); break;
        case SWPLUGIN_VALUE_I64: one.num(v->i64); break;
        case SWPLUGIN_VALUE_U64: one.num(v->u64); break;
        case SWPLUGIN_VALUE_F64: one.num(v->f64); break;
        case SWPLUGIN_VALUE_TEXT: one.str(textData); break;
        case SWPLUGIN_VALUE_U64_ARRAY: one.arr(); for (uint32_t i = 0; i < v->count; ++i) one.num(v->u64_items[i]); one.end(); break;
        }
        one.end(); size_t addition = one.out.size() - 2 + (sink->names.empty() ? 0 : 1);
        if (sink->written + addition > SWPLUGIN_MAX_IPC_BYTES) { sink->invalid = true; return SWPLUGIN_E_LIMIT; }
        sink->names.insert(k); sink->fields.key(k.c_str());
        switch (v->type) {
        case SWPLUGIN_VALUE_BOOL: sink->fields.boolean(v->i64 != 0); break;
        case SWPLUGIN_VALUE_I64: sink->fields.num(v->i64); break;
        case SWPLUGIN_VALUE_U64: sink->fields.num(v->u64); break;
        case SWPLUGIN_VALUE_F64: sink->fields.num(v->f64); break;
        case SWPLUGIN_VALUE_TEXT: sink->fields.str(textData); break;
        case SWPLUGIN_VALUE_U64_ARRAY: sink->fields.arr(); for (uint32_t i = 0; i < v->count; ++i) sink->fields.num(v->u64_items[i]); sink->fields.end(); break;
        }
        sink->written += addition; return SWPLUGIN_OK;
    }
    static SwResult SWPLUGIN_CALL write_row(void* p, SwWriteSink* sink, const SwText* row, const SwText* value) {
        SwResult rc; ApiContext* c = context(p, Phase::status, rc); if (!c) return rc;
        if (!sink || sink->host != c->host || sink->slot != c->slot || !sink->status) return SWPLUGIN_E_PHASE;
        std::string key, val;
        if (!read_text(row, 63, key) || !c->slot->rowSet.count(key) || !read_text(value, 512, val, true) || sink->rowValues.count(key)) {
            sink->invalid = true; return SWPLUGIN_E_INVALID;
        }
        json::JsonW one; one.obj().kv(key.c_str(), val).end(); size_t addition = one.out.size() - 2 + (sink->rowValues.empty() ? 0 : 1);
        if (sink->written + addition > SWPLUGIN_MAX_IPC_BYTES) { sink->invalid = true; return SWPLUGIN_E_LIMIT; }
        sink->written += addition; sink->rowValues[key] = std::move(val); return SWPLUGIN_OK;
    }
    static SwResult SWPLUGIN_CALL with_interface(void* p, const SwText* provider, const SwText* name,
                                                  const SwVersion* minimum, uint32_t minBytes,
                                                  SwInterfaceVisit visit, void* user) {
        SwResult rc; ApiContext* c = context(p, Phase::none, rc); if (!c) return rc;
        if (current.phase != Phase::init && current.phase != Phase::game && current.phase != Phase::ipc && current.phase != Phase::config)
            return SWPLUGIN_E_PHASE;
        std::string providerId, interfaceName; Version min{};
        if (!read_text(provider, 32, providerId) || !read_text(name, 63, interfaceName) || !minimum ||
            !valid_version(*minimum, min) || !visit || minBytes < sizeof(uint32_t) || minBytes > SWPLUGIN_MAX_INTERFACE_BYTES) return SWPLUGIN_E_INVALID;
        bool declared = false, resolved = false;
        for (const Dependency& d : c->slot->dependencies) if (d.id == providerId) { declared = true; resolved = d.resolved; break; }
        if (!declared || !resolved) return SWPLUGIN_E_NOT_FOUND;
        Slot* target = nullptr;
        for (auto& candidate : c->host->slots) if (candidate->meta.id == providerId) { target = candidate.get(); break; }
        if (!target || !target->active) return SWPLUGIN_E_NOT_FOUND;
        const Interface* found = nullptr;
        for (const Interface& i : target->interfaces) if (i.name == interfaceName) { found = &i; break; }
        if (!found) return SWPLUGIN_E_NOT_FOUND;
        if (found->version.major != min.major || compare_version(found->version, min) < 0 || found->bytes < minBytes)
            return SWPLUGIN_E_ABI;
        SwInterfaceView view{}; view.size = sizeof view; view.table_bytes = found->bytes;
        view.version = SwVersion{ sizeof(SwVersion), found->version.major, found->version.minor, found->version.patch };
        view.table = found->table; view.provider_context = found->context;
        Execution previous = current; current = { c->host, c->slot, Phase::visit }; ++c->host->callbackDepth;
        try { rc = visit(user, &view); }
        catch (...) { rc = SWPLUGIN_E_INTERNAL; c->host->mark_failure(*c->slot); }
        current = previous; --c->host->callbackDepth;
        if (c->host->callbackDepth == 0) c->host->drain_quarantine();
        return rc;
    }
};

// One fully walked ch2 msgType 18 frame to `peer` (`es`: its entries, walked from frame + 8). The plug-ins get the
// server's own entries first (on_game_pose: the original X, flag and pose, never the relay's edits), then the relay
// observes the frame and builds its edited copy. Kept in one function so the order and the source of the poses are tested.
inline uint8_t* on_ch2_frame(Host* host, relay18::State& st, const relay18::Params& p, uint64_t peer, uint32_t tick,
                             const uint8_t* frame, uint32_t cub, const rec::Entry18* es, int n, uint32_t& outcub,
                             bool rewrite) {
    if (host) host->dispatch_game_poses(peer, tick, frame + 8, (int)cub - 8, es, n);
    return relay18::on_ch2(st, p, peer, frame, cub, es, n, outcub, rewrite);
}

} // namespace pluginhost
