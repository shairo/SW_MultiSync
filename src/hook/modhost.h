// modhost.h — shared ABI host for DLL and offline replay tools. No DLL loading here.
#pragma once
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include "../modapi/swmod.h"
#include "../common/json.h"
#include "config.h"
#include "relay18.h"

namespace modhost {

enum class Phase { none, init, runtime, shutdown };
struct Slot;
struct Host;
struct ApiContext { Host* host = nullptr; Slot* slot = nullptr; };
struct ConfigValue { SwConfigDef def{}; std::string key, labelEn, labelJa, helpEn, helpJa, legacy; double value = 0; };
struct Slot {
    ApiContext ctx{};
    SwModApi api{};
    uint32_t owner = 0;
    bool initialized = false, active = false, registrationError = false;
    std::string id, name, version, file;
    std::vector<std::string> commands;
    std::vector<ConfigValue> configs;
    std::vector<std::string> rows;
    std::unordered_set<std::string> rowSet;
    std::unordered_map<std::string, std::string> rowLabelEn, rowLabelJa;
};
struct StatusOutput { std::string data = "{}", rows = "{}"; std::unordered_map<std::string, std::string> rowValues; };

} // namespace modhost

struct SwWriteSink {
    modhost::Host* host = nullptr;
    modhost::Slot* slot = nullptr;
    bool status = false, invalid = false;
    json::JsonW fields;
    std::unordered_set<std::string> names;
    std::unordered_map<std::string, std::string> rowValues;
    size_t written = 0;
    SwWriteSink() { fields.obj(); }
    std::string finish() { fields.end(); return fields.out; }
};

namespace modhost {

struct Host {
    relay18::State& relay;
    SwWorldTick world{};
    SwHostApi api{};
    std::vector<std::unique_ptr<Slot>> slots;
    std::unordered_map<std::string, Slot*> commands;
    std::unordered_map<std::string, std::pair<Slot*, size_t>> configs;
    std::unordered_map<std::string, Slot*> legacyKeys;
    void (*logger)(uint32_t, const char*) = nullptr;
    bool deferInitialConfig = false;

    explicit Host(relay18::State& r, void (*logfn)(uint32_t, const char*) = nullptr) : relay(r), logger(logfn) {
        world.size = sizeof world;
        api.size = sizeof api; api.abi_major = SWMOD_ABI_MAJOR; api.abi_minor = SWMOD_ABI_MINOR;
        api.capabilities = SWMOD_CAP_EXTERNAL; api.host_context = this;
        api.register_command = register_command; api.register_config = register_config;
        api.register_status_row = register_status_row; api.get_world_tick = get_world_tick;
        api.get_vehicle = get_vehicle; api.get_external_counters = get_external_counters;
        api.log = log; api.put_external = put_external; api.drop_external = drop_external;
        api.drop_all_external = drop_all_external; api.set_appearance = set_appearance;
        api.put_body_pose = put_body_pose; api.clear_body_pose = clear_body_pose;
        api.write_field = write_field; api.write_row = write_row;
    }
    ~Host() {
        for (auto it = slots.rbegin(); it != slots.rend(); ++it) {
            Slot& s = **it;
            if (s.active) { relay18::drop_all_external(relay, s.owner); call_shutdown(s); s.active = false; }
        }
    }

    void set_world_tick(uint32_t tick, bool known = true, uint64_t generation = 1) {
        world.known = known ? 1u : 0u; world.tick = known ? tick : 0; world.generation = generation;
    }

    SwResult load(SwModInit init) {
        if (!init || slots.size() >= SWMOD_MAX_MODS) return SWMOD_E_LIMIT;
        std::unique_ptr<Slot> p(new Slot());
        Slot& s = *p; s.owner = (uint32_t)slots.size() + 1; s.ctx = { this, &s };
        s.api.size = sizeof s.api;
        Execution previous = current; current = { this, &s, Phase::init };
        SwResult rc = SWMOD_E_INTERNAL;
        try { rc = init(&api, &s.api); } catch (...) { rc = SWMOD_E_INTERNAL; }
        current = previous;
        if (rc != SWMOD_OK) return rc;
        s.initialized = true;
        const uint32_t minApiSize = (uint32_t)(offsetof(SwModApi, shutdown) + sizeof(s.api.shutdown));
        if (s.api.size < minApiSize || s.api.size > sizeof(SwModApi) ||
            s.api.required_major != SWMOD_ABI_MAJOR || s.api.required_minor > SWMOD_ABI_MINOR) return SWMOD_E_ABI;
        if (s.api.reserved != 0 || s.registrationError || !s.api.shutdown || (s.commands.size() && !s.api.on_ipc)) {
            call_shutdown(s); return s.registrationError ? SWMOD_E_INVALID : SWMOD_E_ABI;
        }
        if (!read_text(&s.api.mod_id, 32, s.id) || !valid_id(s.id) ||
            !read_text(&s.api.name, 128, s.name) || s.name.empty() ||
            !read_text(&s.api.version, 128, s.version) || s.version.empty()) {
            call_shutdown(s); return SWMOD_E_INVALID;
        }
        for (const auto& q : slots) if (q->active && q->id == s.id) { call_shutdown(s); return SWMOD_E_CONFLICT; }
        for (const std::string& c : s.commands) if (commands.count(c) || configs.count(c)) { call_shutdown(s); return SWMOD_E_CONFLICT; }
        for (const ConfigValue& c : s.configs) {
            std::string full = s.id + "." + c.key;
            if (configs.count(full) || (!c.legacy.empty() && legacyKeys.count(c.legacy)) ||
                commands.count(full) || (!c.legacy.empty() && config::find_field(c.legacy.c_str()))) {
                call_shutdown(s); return SWMOD_E_CONFLICT;
            }
        }
        Slot* raw = p.get(); slots.push_back(std::move(p)); raw->active = true;
        for (const std::string& c : raw->commands) commands[c] = raw;
        for (size_t i = 0; i < raw->configs.size(); ++i) {
            ConfigValue& c = raw->configs[i];
            configs[raw->id + "." + c.key] = { raw, i };
            if (!c.legacy.empty()) legacyKeys[c.legacy] = raw;
        }
        if (!deferInitialConfig) notify_initial_config(*raw);
        return SWMOD_OK;
    }

    void notify_initial_configs() { for (auto& p : slots) if (p->active) notify_initial_config(*p); }

    int load_config_file(const std::string& path, bool initial) {
        bool opened = false; auto entries = config::read_ini(path, opened); if (!opened) return -1;
        struct Pending { Slot* slot; ConfigValue* config; double value; bool changed; };
        std::vector<Pending> pending; int applied = 0;
        for (auto& p : slots) if (p->active) for (ConfigValue& c : p->configs) {
            bool found = false, official = false; double value = c.value;
            auto valid_value = [&](double candidate, double& normalized) {
                if (!std::isfinite(candidate)) return false;
                if (c.def.type == SWMOD_CFG_BOOL) { normalized = std::trunc(candidate + 0.5) != 0 ? 1 : 0; return true; }
                if (candidate < c.def.min_value || candidate > c.def.max_value ||
                    (c.def.type == SWMOD_CFG_I32 && std::floor(candidate) != candidate)) return false;
                normalized = candidate; return true;
            };
            for (const auto& e : entries) {
                double parsed = 0;
                if (e.section.empty() && !c.legacy.empty() && e.key == c.legacy && !official && valid_value(e.value, parsed)) {
                    value = parsed; found = true;
                }
                if (e.section == "mod." + p->id && e.key == c.key && valid_value(e.value, parsed)) {
                    value = parsed; found = true; official = true;
                }
            }
            if (!found) continue;
            bool changed = c.value != value; c.value = value; pending.push_back({ p.get(), &c, value, changed }); ++applied;
        }
        if (!initial) for (const Pending& q : pending) if (q.changed && q.slot->active && q.slot->api.on_config) {
            SwConfigChange change{}; change.size = sizeof change; change.reason = SWMOD_CFG_RELOAD;
            change.key = text(q.config->key); change.value = q.value;
            invoke(*q.slot, Phase::runtime, [&] { q.slot->api.on_config(q.slot->api.mod_context, &change); });
        }
        return applied;
    }

    std::vector<config::IniValue> ini_values() const {
        std::vector<config::IniValue> out;
        for (const auto& p : slots) if (p->active) for (const auto& c : p->configs)
            out.push_back({ "mod." + p->id, c.key, c.value, c.helpEn });
        return out;
    }

    SwResult set_config(const std::string& fullName, double value, uint32_t reason = SWMOD_CFG_SET) {
        auto it = configs.find(fullName);
        if (it == configs.end() || !it->second.first->active) return SWMOD_E_NOT_FOUND;
        if (!std::isfinite(value) || (reason != SWMOD_CFG_SET && reason != SWMOD_CFG_RELOAD && reason != SWMOD_CFG_INITIAL)) return SWMOD_E_INVALID;
        Slot& s = *it->second.first; ConfigValue& c = s.configs[it->second.second];
        if (value < c.def.min_value || value > c.def.max_value) return SWMOD_E_INVALID;
        if (c.def.type == SWMOD_CFG_BOOL && value != 0 && value != 1) return SWMOD_E_INVALID;
        if (c.def.type == SWMOD_CFG_I32 && (std::floor(value) != value || value < INT32_MIN || value > INT32_MAX)) return SWMOD_E_INVALID;
        double normalized = value;
        if (c.def.type == SWMOD_CFG_BOOL) normalized = value != 0 ? 1 : 0;
        else if (c.def.type == SWMOD_CFG_I32) normalized = (int32_t)value;
        if (c.value == normalized && reason != SWMOD_CFG_INITIAL) return SWMOD_OK;
        c.value = normalized;
        if (s.api.on_config) {
            SwConfigChange change{}; change.size = sizeof change; change.reason = reason;
            change.key = text(c.key); change.value = normalized;
            invoke(s, Phase::runtime, [&] { s.api.on_config(s.api.mod_context, &change); });
        }
        return SWMOD_OK;
    }

    SwResult dispatch_game_pose(const SwGamePose& pose) {
        for (auto& p : slots) if (p->active && p->api.on_game_pose)
            invoke(*p, Phase::runtime, [&] { p->api.on_game_pose(p->api.mod_context, &pose); });
        return SWMOD_OK;
    }
    SwResult dispatch_game_poses(uint64_t peer, uint32_t tick, const uint8_t* body, int bodyBytes,
                                 const rec::Entry18* entries, int count) {
        for (int i = 0; i < count; ++i) {
            const rec::Entry18& e = entries[i]; int off = rec::t18_body_off(e, e.heavy);
            if (off < 0 || off + 40 > bodyBytes) continue;
            SwGamePose p{}; p.size = sizeof p; p.vehicle_id = e.vehicleId; p.peer_id = peer; p.tick = tick;
            p.x_ticks = e.gap; p.body_count = e.bodyCount; p.heavy_index = e.heavy; p.flag = e.flag;
            p.idle = e.gap >= 1 && e.gap <= 720 ? 0 : 1;
            memcpy(p.native_q, body + off, sizeof p.native_q);
            memcpy(p.position_m, body + off + 16, sizeof p.position_m);
            dispatch_game_pose(p);
        }
        return SWMOD_OK;
    }
    SwResult dispatch_removed(const SwVehicleRemoved& event) {
        for (auto& p : slots) if (p->active && p->api.on_vehicle_removed)
            invoke(*p, Phase::runtime, [&] { p->api.on_vehicle_removed(p->api.mod_context, &event); });
        return SWMOD_OK;
    }
    SwResult dispatch_reset(const SwWorldReset& event) {
        for (auto& p : slots) if (p->active && p->api.on_world_reset)
            invoke(*p, Phase::runtime, [&] { p->api.on_world_reset(p->api.mod_context, &event); });
        return SWMOD_OK;
    }
    SwResult dispatch_tick(const SwWorldTick& event) {
        world = event;
        for (auto& p : slots) if (p->active && p->api.on_tick)
            invoke(*p, Phase::runtime, [&] { p->api.on_tick(p->api.mod_context, &event); });
        return SWMOD_OK;
    }

    std::string ipc(const char* line) {
        std::string requestIdText; bool hasRequestId = json::get_str(line, "id", requestIdText);
        auto makeReply = [&](bool ok, const std::string& fields, const char* error = nullptr) {
            json::JsonW w; w.obj().kvb("ok", ok);
            if (hasRequestId) w.kv("id", requestIdText);
            if (error) w.kv("error", error);
            if (fields.size() > 2) w.out += "," + fields.substr(1, fields.size() - 2);
            w.end(); return w.out;
        };
        std::string command;
        if (!json::get_str(line, "cmd", command)) return makeReply(false, "{}", "missing cmd");
        auto it = commands.find(command);
        if (it == commands.end() || !it->second->active) return makeReply(false, "{}", "unknown command");
        Slot& s = *it->second;
        SwWriteSink sink; sink.host = this; sink.slot = &s; sink.status = false;
        SwIpcRequest req{}; req.size = sizeof req; req.command = text(command);
        std::string lineCopy = line ? line : "";
        req.line = text(lineCopy); req.reply = &sink;
        SwResult rc = SWMOD_E_INTERNAL;
        if (s.api.on_ipc) invoke_result(s, Phase::runtime, [&] { rc = s.api.on_ipc(s.api.mod_context, &req); });
        if (sink.invalid) return makeReply(false, "{}", "invalid MOD reply");
        std::string body = sink.finish();
        if (body.size() > 8192) return makeReply(false, "{}", "MOD reply too large");
        return makeReply(rc == SWMOD_OK, body);
    }

    StatusOutput status(const std::string& id) {
        StatusOutput result; Slot* s = find_mod(id); if (!s) return result;
        SwWriteSink sink; sink.host = this; sink.slot = s; sink.status = true;
        if (s->api.on_status) invoke(*s, Phase::runtime, [&] { s->api.on_status(s->api.mod_context, &sink); });
        if (sink.invalid) return result;
        result.data = sink.finish();
        json::JsonW rows; rows.obj();
        for (const std::string& key : s->rows) {
            auto it = sink.rowValues.find(key); if (it != sink.rowValues.end()) rows.kv(key.c_str(), it->second);
        }
        rows.end(); if (rows.out.size() > 8192) return StatusOutput{}; result.rows = rows.out; result.rowValues = std::move(sink.rowValues);
        return result;
    }
    std::string status_data(const std::string& id) { return status(id).data; }
    std::string status_rows(const std::string& id) { return status(id).rows; }
    Slot* find_mod(const std::string& id) {
        for (auto& p : slots) if (p->active && p->id == id) return p.get();
        return nullptr;
    }
    double config_value(const std::string& fullName, double fallback = 0) const {
        auto it = configs.find(fullName); return it == configs.end() ? fallback : it->second.first->configs[it->second.second].value;
    }

    bool has_command(const std::string& name) const { auto it = commands.find(name); return it != commands.end() && it->second->active; }

    void write_status_items(json::JsonW& w) {
        w.key("mods").arr();
        for (auto& p : slots) {
            Slot& s = *p; StatusOutput q = status(s.id);
            w.obj().kv("file", s.file).kv("id", s.id).kv("name", s.name).kv("version", s.version)
             .kv("abiMajor", s.api.required_major).kv("abiMinor", s.api.required_minor)
             .kv("state", s.active ? "active" : "disabled");
            w.key("commands").arr(); for (const auto& c : s.commands) w.str(c); w.end();
            w.key("rows").arr();
            for (const auto& key : s.rows) {
                w.obj().kv("key", key).kv("label", s.rowLabelEn[key]).kv("labelJa", s.rowLabelJa[key]);
                auto value = q.rowValues.find(key); if (value != q.rowValues.end()) w.kv("value", value->second);
                w.end();
            }
            w.end().key("data").raw(q.data).end();
        }
    }

    void shutdown_all() {
        for (auto it = slots.rbegin(); it != slots.rend(); ++it) {
            Slot& s = **it;
            if (s.active) { relay18::drop_all_external(relay, s.owner); call_shutdown(s); s.active = false; }
        }
    }

private:
    struct Execution { Host* host = nullptr; Slot* slot = nullptr; Phase phase = Phase::none; };
    inline static thread_local Execution current{};
    static SwText text(const std::string& s) { return SwText{ sizeof(SwText), (uint32_t)s.size(), s.data() }; }
    static bool read_text(const SwText* t, uint32_t maxBytes, std::string& out, bool allowEmpty = false) {
        if (!t || t->size < sizeof(SwText) || t->bytes > maxBytes || (!allowEmpty && !t->bytes) ||
            (t->bytes && !t->data) || (t->bytes && memchr(t->data, 0, t->bytes))) return false;
        out.assign(t->data ? t->data : "", t->bytes);
        return valid_utf8(out);
    }
    static bool valid_utf8(const std::string& s) {
        const unsigned char* p = (const unsigned char*)s.data(); size_t i = 0;
        while (i < s.size()) {
            unsigned char c = p[i++]; if (c < 0x80) continue;
            if (c >= 0xC2 && c <= 0xDF) {
                if (i >= s.size() || (p[i++] & 0xC0) != 0x80) return false;
            } else if (c >= 0xE0 && c <= 0xEF) {
                if (i + 1 >= s.size()) return false;
                unsigned char b1 = p[i++], b2 = p[i++];
                if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 ||
                    (c == 0xE0 && b1 < 0xA0) || (c == 0xED && b1 >= 0xA0)) return false;
            } else if (c >= 0xF0 && c <= 0xF4) {
                if (i + 2 >= s.size()) return false;
                unsigned char b1 = p[i++], b2 = p[i++], b3 = p[i++];
                if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80 ||
                    (c == 0xF0 && b1 < 0x90) || (c == 0xF4 && b1 > 0x8F)) return false;
            } else return false;
        }
        return true;
    }
    static bool valid_id(const std::string& s) {
        if (s.empty() || s.size() > 32 || s[0] < 'a' || s[0] > 'z') return false;
        for (char c : s) if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
        return true;
    }
    static bool valid_key(const std::string& s) {
        if (s.empty() || s.size() > 63 || !((s[0] >= 'A' && s[0] <= 'Z') || (s[0] >= 'a' && s[0] <= 'z'))) return false;
        for (char c : s) if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
        return true;
    }
    static bool valid_command(const std::string& s) {
        if (s.empty() || s.size() > 63) return false;
        size_t at = 0;
        while (at < s.size()) {
            size_t end = s.find('.', at); if (end == std::string::npos) end = s.size();
            std::string part = s.substr(at, end - at); if (!valid_key(part)) return false;
            at = end + 1;
        }
        return s.back() != '.';
    }
    static bool reserved_command(const std::string& s) {
        static const char* names[] = { "ping", "version", "status", "stats.get", "peers.get", "vehicles.get",
            "relay.set", "capture.start", "capture.stop", "capture.mark", "config.get", "config.set",
            "config.reload", "config.save", "debug.hold", "debug.release", "debug.nudge", "unload" };
        for (const char* n : names) if (s == n) return true;
        return false;
    }
    void notify_initial_config(Slot& s) {
        if (!s.api.on_config) return;
        for (ConfigValue& c : s.configs) {
            if (!s.active) break;
            SwConfigChange change{}; change.size = sizeof change; change.reason = SWMOD_CFG_INITIAL;
            change.key = text(c.key); change.value = c.value;
            invoke(s, Phase::runtime, [&] { s.api.on_config(s.api.mod_context, &change); });
        }
    }
    template<class F> void invoke(Slot& s, Phase phase, F fn) {
        Execution prev = current; current = { this, &s, phase };
        try { fn(); } catch (...) { isolate(s); }
        current = prev;
    }
    template<class F> void invoke_result(Slot& s, Phase phase, F fn) {
        Execution prev = current; current = { this, &s, phase };
        try { fn(); } catch (...) { isolate(s); }
        current = prev;
    }
    void isolate(Slot& s) {
        if (!s.active) return;
        relay18::drop_all_external(relay, s.owner); s.active = false;
        for (const auto& c : s.commands) commands.erase(c);
        for (auto it = configs.begin(); it != configs.end();) {
            if (it->second.first == &s) it = configs.erase(it); else ++it;
        }
        for (auto it = legacyKeys.begin(); it != legacyKeys.end();) {
            if (it->second == &s) it = legacyKeys.erase(it); else ++it;
        }
        if (logger) logger(SWMOD_LOG_ERROR, "MOD callback failed; disabled slot");
    }
    void call_shutdown(Slot& s) {
        if (!s.initialized || !s.api.shutdown) return;
        Execution prev = current; current = { this, &s, Phase::shutdown };
        try { s.api.shutdown(s.api.mod_context); } catch (...) {}
        current = prev; s.initialized = false;
    }
    static ApiContext* context(void* p, Phase required, SwResult& result) {
        Host* h = static_cast<Host*>(p);
        if (!h || current.host != h || !current.slot || current.phase == Phase::none) {
            result = SWMOD_E_PHASE; return nullptr;
        }
        ApiContext* c = &current.slot->ctx;
        if (required != Phase::none && current.phase != required) { result = SWMOD_E_PHASE; return nullptr; }
        if (!c->slot->active && current.phase != Phase::init && current.phase != Phase::shutdown) { result = SWMOD_E_PHASE; return nullptr; }
        result = SWMOD_OK; return c;
    }
    static SwResult SWMOD_CALL register_command(void* p, const SwText* t) {
        SwResult rc; ApiContext* c = context(p, Phase::init, rc); if (!c) return rc;
        std::string name; if (!read_text(t, 63, name) || !valid_command(name)) { c->slot->registrationError = true; return SWMOD_E_INVALID; }
        if (reserved_command(name)) { c->slot->registrationError = true; return SWMOD_E_CONFLICT; }
        if (c->slot->commands.size() >= SWMOD_MAX_COMMANDS) { c->slot->registrationError = true; return SWMOD_E_LIMIT; }
        if (std::find(c->slot->commands.begin(), c->slot->commands.end(), name) != c->slot->commands.end()) { c->slot->registrationError = true; return SWMOD_E_CONFLICT; }
        c->slot->commands.push_back(name); return SWMOD_OK;
    }
    static SwResult SWMOD_CALL register_config(void* p, const SwConfigDef* d) {
        SwResult rc; ApiContext* c = context(p, Phase::init, rc); if (!c) return rc;
        if (c->slot->configs.size() >= SWMOD_MAX_CONFIG_KEYS) { c->slot->registrationError = true; return SWMOD_E_LIMIT; }
        if (!d || d->size < sizeof(SwConfigDef) || d->reserved || !std::isfinite(d->default_value) ||
            !std::isfinite(d->min_value) || !std::isfinite(d->max_value) || d->min_value > d->max_value ||
            d->default_value < d->min_value || d->default_value > d->max_value ||
            (d->type != SWMOD_CFG_BOOL && d->type != SWMOD_CFG_I32 && d->type != SWMOD_CFG_F64) ||
            (d->flags & ~SWMOD_CFG_SHOW)) { c->slot->registrationError = true; return SWMOD_E_INVALID; }
        ConfigValue v; v.def = *d;
        if (!read_text(&d->key, 63, v.key) || !valid_key(v.key) ||
            !read_text(&d->label_en, 128, v.labelEn) || !read_text(&d->label_ja, 128, v.labelJa) ||
            !read_text(&d->help_en, 512, v.helpEn, true) || !read_text(&d->help_ja, 512, v.helpJa, true) ||
            !read_text(&d->legacy_root_key, 63, v.legacy, true) || (!v.legacy.empty() && !valid_key(v.legacy))) {
            c->slot->registrationError = true; return SWMOD_E_INVALID;
        }
        if (d->type == SWMOD_CFG_BOOL && (d->min_value != 0 || d->max_value != 1 || (d->default_value != 0 && d->default_value != 1))) {
            c->slot->registrationError = true; return SWMOD_E_INVALID;
        }
        if (d->type == SWMOD_CFG_I32 && (std::floor(d->default_value) != d->default_value ||
            std::floor(d->min_value) != d->min_value || std::floor(d->max_value) != d->max_value ||
            d->min_value < INT32_MIN || d->max_value > INT32_MAX)) {
            c->slot->registrationError = true; return SWMOD_E_INVALID;
        }
        for (const auto& old : c->slot->configs) if (old.key == v.key || (!v.legacy.empty() && old.legacy == v.legacy)) {
            c->slot->registrationError = true; return SWMOD_E_CONFLICT;
        }
        v.value = d->default_value; c->slot->configs.push_back(std::move(v)); return SWMOD_OK;
    }
    static SwResult SWMOD_CALL register_status_row(void* p, const SwStatusRow* d) {
        SwResult rc; ApiContext* c = context(p, Phase::init, rc); if (!c) return rc;
        if (!d || d->size < sizeof(SwStatusRow) || d->reserved || c->slot->rows.size() >= SWMOD_MAX_STATUS_ROWS) {
            c->slot->registrationError = true; return d && c->slot->rows.size() >= SWMOD_MAX_STATUS_ROWS ? SWMOD_E_LIMIT : SWMOD_E_INVALID;
        }
        std::string key, en, ja;
        if (!read_text(&d->key, 63, key) || !valid_key(key) || !read_text(&d->label_en, 128, en) ||
            !read_text(&d->label_ja, 128, ja) || c->slot->rowSet.count(key)) { c->slot->registrationError = true; return SWMOD_E_INVALID; }
        c->slot->rows.push_back(key); c->slot->rowSet.insert(key);
        c->slot->rowLabelEn[key] = en; c->slot->rowLabelJa[key] = ja; return SWMOD_OK;
    }
    static SwResult SWMOD_CALL get_world_tick(void* p, SwWorldTick* out) {
        SwResult rc; ApiContext* c = context(p, Phase::none, rc); if (!c) return rc;
        if (!out || out->size < sizeof(SwWorldTick)) return SWMOD_E_INVALID;
        *out = c->host->world; return SWMOD_OK;
    }
    static SwResult SWMOD_CALL get_vehicle(void* p, uint32_t vid, SwVehicleInfo* out) {
        SwResult rc; ApiContext* c = context(p, Phase::none, rc); if (!c) return rc;
        if (!out || out->size < sizeof(SwVehicleInfo)) return SWMOD_E_INVALID;
        memset(out, 0, sizeof *out); out->size = sizeof *out;
        auto it = c->host->relay.srcs.find(vid); if (it == c->host->relay.srcs.end() || !it->second.hasNative) return SWMOD_E_NOT_FOUND;
        const relay18::Src& s = it->second; out->vehicle_id = vid; out->has_template = !s.idle && s.hist.n > 0 && !s.hist.tmpl.empty();
        out->idle = s.idle ? 1u : 0u; out->native_tick = s.nativeTick; out->body_count = s.nativeBodyCount; out->heavy_index = s.nativeHeavy;
        return SWMOD_OK;
    }
    static SwResult SWMOD_CALL get_external_counters(void* p, SwExternalCounters* out) {
        SwResult rc; ApiContext* c = context(p, Phase::none, rc); if (!c) return rc;
        if (!out || out->size < sizeof(SwExternalCounters)) return SWMOD_E_INVALID;
        memset(out, 0, sizeof *out); out->size = sizeof *out;
        const auto& q = c->host->relay.extOwnerCounters[c->slot->owner];
        out->samples = q.samples; out->no_template = q.noTemplate; out->idle = q.idle; out->heavy_not_zero = q.heavyNotZero;
        out->old = q.old; out->dropped = q.dropped; out->gone = q.gone; out->stale = q.stale; out->handback = q.handback;
        out->empty_stops = c->host->relay.cnt.emptyStops; return SWMOD_OK;
    }
    static SwResult SWMOD_CALL log(void* p, uint32_t level, const SwText* msg) {
        SwResult rc; ApiContext* c = context(p, Phase::none, rc); if (!c) return rc;
        std::string value; if (level < SWMOD_LOG_INFO || level > SWMOD_LOG_ERROR || !read_text(msg, 1024, value, true)) return SWMOD_E_INVALID;
        if (c->host->logger) c->host->logger(level, value.c_str()); return SWMOD_OK;
    }
    static SwResult SWMOD_CALL put_external(void* p, const SwExternalPose* pose) {
        SwResult rc; ApiContext* c = context(p, Phase::runtime, rc); if (!c) return rc;
        if (!pose || pose->size < sizeof(SwExternalPose) || pose->tick == 0 ||
            !std::isfinite(pose->position_m[0]) || !std::isfinite(pose->position_m[1]) || !std::isfinite(pose->position_m[2])) return SWMOD_E_INVALID;
        double qn2 = 0;
        for (float v : pose->native_q) { if (!std::isfinite(v)) return SWMOD_E_INVALID; qn2 += (double)v * v; }
        if (!std::isfinite(qn2) || fabs(std::sqrt(qn2) - 1.0) > 0.001) return SWMOD_E_INVALID;
        int gap = pose->gap_ticks < 1 ? 1 : pose->gap_ticks > 720 ? 720 : pose->gap_ticks;
        relay18::ExternalResult result = relay18::observe_external(c->host->relay, c->slot->owner, pose->vehicle_id,
            pose->tick, pose->position_m, pose->native_q, gap);
        switch (result) {
        case relay18::kExternalAccepted: return SWMOD_OK;
        case relay18::kExternalNoTemplate: return SWMOD_E_NO_TEMPLATE;
        case relay18::kExternalIdle: return SWMOD_E_IDLE;
        case relay18::kExternalHeavyNotZero: return SWMOD_E_HEAVY_NOT_ZERO;
        case relay18::kExternalOld: return SWMOD_E_OLD;
        case relay18::kExternalConflict: return SWMOD_E_CONFLICT;
        default: return SWMOD_E_INVALID;
        }
    }
    static SwResult SWMOD_CALL drop_external(void* p, uint32_t vid) {
        SwResult rc; ApiContext* c = context(p, Phase::runtime, rc); if (!c) return rc;
        relay18::drop_external(c->host->relay, c->slot->owner, vid); return SWMOD_OK;
    }
    static SwResult SWMOD_CALL drop_all_external(void* p) {
        SwResult rc; ApiContext* c = context(p, Phase::runtime, rc); if (!c) return rc;
        relay18::drop_all_external(c->host->relay, c->slot->owner); return SWMOD_OK;
    }
    static SwResult SWMOD_CALL set_appearance(void* p, const SwAppearance*) {
        SwResult rc; return context(p, Phase::runtime, rc) ? SWMOD_E_UNSUPPORTED : rc;
    }
    static SwResult SWMOD_CALL put_body_pose(void* p, const SwBodyPose*) {
        SwResult rc; return context(p, Phase::runtime, rc) ? SWMOD_E_UNSUPPORTED : rc;
    }
    static SwResult SWMOD_CALL clear_body_pose(void* p, uint32_t, uint16_t) {
        SwResult rc; return context(p, Phase::runtime, rc) ? SWMOD_E_UNSUPPORTED : rc;
    }
    static SwResult SWMOD_CALL write_field(void* p, SwWriteSink* sink, const SwText* key, const SwValue* v) {
        SwResult rc; ApiContext* c = context(p, Phase::runtime, rc); if (!c) return rc;
        if (!sink || sink->host != c->host || sink->slot != c->slot || !v) return SWMOD_E_PHASE;
        if (v->size < sizeof(SwValue) || v->reserved != 0) { sink->invalid = true; return SWMOD_E_INVALID; }
        std::string k, textData;
        if (!read_text(key, 63, k) || !valid_key(k) || sink->names.count(k)) { sink->invalid = true; return SWMOD_E_INVALID; }
        switch (v->type) {
        case SWMOD_VALUE_BOOL: if (v->i64 != 0 && v->i64 != 1) { sink->invalid = true; return SWMOD_E_INVALID; } break;
        case SWMOD_VALUE_I64: case SWMOD_VALUE_U64: break;
        case SWMOD_VALUE_F64: if (!std::isfinite(v->f64)) { sink->invalid = true; return SWMOD_E_INVALID; } break;
        case SWMOD_VALUE_TEXT:
            if (!read_text(&v->text, 512, textData, true)) { sink->invalid = true; return SWMOD_E_INVALID; }
            break;
        case SWMOD_VALUE_U64_ARRAY:
            if (v->count > 32 || (v->count && !v->u64_items)) { sink->invalid = true; return SWMOD_E_INVALID; }
            break;
        default: sink->invalid = true; return SWMOD_E_INVALID;
        }
        json::JsonW one; one.obj(); one.key(k.c_str());
        switch (v->type) {
        case SWMOD_VALUE_BOOL: one.boolean(v->i64 != 0); break;
        case SWMOD_VALUE_I64: one.num(v->i64); break;
        case SWMOD_VALUE_U64: one.num(v->u64); break;
        case SWMOD_VALUE_F64: one.num(v->f64); break;
        case SWMOD_VALUE_TEXT: one.str(textData); break;
        case SWMOD_VALUE_U64_ARRAY:
            one.arr(); for (uint32_t i = 0; i < v->count; ++i) one.num(v->u64_items[i]); one.end(); break;
        }
        one.end();
        const size_t addition = one.out.size() - 2 + (sink->names.empty() ? 0 : 1);
        if (sink->written + addition > 8192) { sink->invalid = true; return SWMOD_E_LIMIT; }
        sink->names.insert(k); sink->fields.key(k.c_str());
        switch (v->type) {
        case SWMOD_VALUE_BOOL: sink->fields.boolean(v->i64 != 0); break;
        case SWMOD_VALUE_I64: sink->fields.num(v->i64); break;
        case SWMOD_VALUE_U64: sink->fields.num(v->u64); break;
        case SWMOD_VALUE_F64: sink->fields.num(v->f64); break;
        case SWMOD_VALUE_TEXT: sink->fields.str(textData); break;
        case SWMOD_VALUE_U64_ARRAY:
            sink->fields.arr(); for (uint32_t i = 0; i < v->count; ++i) sink->fields.num(v->u64_items[i]); sink->fields.end(); break;
        }
        sink->written += addition;
        return SWMOD_OK;
    }
    static SwResult SWMOD_CALL write_row(void* p, SwWriteSink* sink, const SwText* row, const SwText* value) {
        SwResult rc; ApiContext* c = context(p, Phase::runtime, rc); if (!c) return rc;
        if (!sink || sink->host != c->host || sink->slot != c->slot || !sink->status) return SWMOD_E_PHASE;
        std::string key, val;
        if (!read_text(row, 63, key) || !c->slot->rowSet.count(key) || !read_text(value, 512, val, true) ||
            sink->rowValues.count(key)) { sink->invalid = true; return SWMOD_E_INVALID; }
        json::JsonW one; one.obj().kv(key.c_str(), val).end();
        const size_t addition = one.out.size() - 2 + (sink->rowValues.empty() ? 0 : 1);
        if (sink->written + addition > 8192) { sink->invalid = true; return SWMOD_E_LIMIT; }
        sink->written += addition;
        sink->rowValues[key] = std::move(val); return SWMOD_OK;
    }
};

} // namespace modhost
