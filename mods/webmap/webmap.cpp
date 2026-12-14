// WebMap MOD entry point and ABI callbacks.
#include <cstring>
#include <string>
#include "feed.h"

namespace {
struct Context { const SwHostApi* host = nullptr; webmap::State state; };

SwText text(const char* s) { return SwText{ sizeof(SwText), (uint32_t)std::strlen(s), s }; }
SwResult field(const SwHostApi* h, void* c, SwWriteSink* sink, const char* key, uint32_t type,
               int64_t i = 0, uint64_t u = 0, double d = 0, const char* str = nullptr) {
    SwValue v{}; v.size = sizeof v; v.type = type; v.i64 = i; v.u64 = u; v.f64 = d;
    if (str) v.text = text(str);
    SwText k = text(key); return h->write_field(c, sink, &k, &v);
}
SwResult config_def(const SwHostApi* h, void* c, const char* key, const char* en, const char* ja,
                    const char* helpEn, const char* helpJa, double value) {
    SwConfigDef d{}; d.size = sizeof d; d.type = SWMOD_CFG_BOOL; d.flags = SWMOD_CFG_SHOW;
    d.key = text(key); d.label_en = text(en); d.label_ja = text(ja); d.help_en = text(helpEn); d.help_ja = text(helpJa);
    d.legacy_root_key = text(key); d.default_value = value; d.min_value = 0; d.max_value = 1;
    return h->register_config(c, &d);
}
SwResult status_row(const SwHostApi* h, void* c, const char* key, const char* en, const char* ja) {
    SwStatusRow r{}; r.size = sizeof r; r.key = text(key); r.label_en = text(en); r.label_ja = text(ja);
    return h->register_status_row(c, &r);
}

void SWMOD_CALL shutdown(void* p) { delete static_cast<Context*>(p); }
void SWMOD_CALL game_pose(void* p, const SwGamePose* pose) {
    if (p && pose && pose->size >= sizeof(SwGamePose)) webmap::on_game_pose(static_cast<Context*>(p)->state, *pose);
}
void SWMOD_CALL removed(void*, const SwVehicleRemoved*) {
    // Preserve the track on a peer-only removal; current matching and trust rules age it naturally.
}
void SWMOD_CALL world_reset(void* p, const SwWorldReset*) {
    if (p) webmap::on_world_reset(static_cast<Context*>(p)->state);
}
void SWMOD_CALL tick(void*, const SwWorldTick*) {}

SwResult SWMOD_CALL ipc(void* p, const SwIpcRequest* req) {
    if (!p || !req || req->size < sizeof(SwIpcRequest) || !req->line.data || req->line.bytes > SWMOD_MAX_IPC_BYTES)
        return SWMOD_E_INVALID;
    Context& c = *static_cast<Context*>(p); const SwHostApi* h = c.host;
    std::string command(req->command.data, req->command.bytes), line(req->line.data, req->line.bytes);
    if (command == "addon.poses") {
        SwWorldTick world{}; world.size = sizeof world;
        int fed = 0; uint32_t now = 0;
        SwResult gr = h->get_world_tick(c.host->host_context, &world);
        if (gr != SWMOD_OK) return gr;
        if (world.known) now = world.tick;
        int n = webmap::on_batch(c.state, h, c.host->host_context, line.c_str(), now, fed);
        if (n < 0) {
            const char* msg = "need tc and data[[id,x,y,z,qx,qy,qz,qw],...]";
            field(h, c.host->host_context, req->reply, "error", SWMOD_VALUE_TEXT, 0, 0, 0, msg);
            return SWMOD_E_INVALID;
        }
        field(h, c.host->host_context, req->reply, "records", SWMOD_VALUE_I64, n);
        field(h, c.host->host_context, req->reply, "fed", SWMOD_VALUE_I64, fed);
        field(h, c.host->host_context, req->reply, "offsetKnown", SWMOD_VALUE_BOOL, c.state.kKnown ? 1 : 0);
        field(h, c.host->host_context, req->reply, "offset", SWMOD_VALUE_I64, c.state.k);
        return SWMOD_OK;
    }
    if (command == "addon.kinds") {
        int n = webmap::on_kinds(c.state, line.c_str());
        field(h, c.host->host_context, req->reply, "vehicles", SWMOD_VALUE_I64, n);
        return SWMOD_OK;
    }
    return SWMOD_E_NOT_FOUND;
}

void SWMOD_CALL status(void* p, SwWriteSink* sink) {
    if (!p) return;
    Context& c = *static_cast<Context*>(p); const SwHostApi* h = c.host; webmap::State& s = c.state;
    webmap::write_status(s, h, h->host_context, sink);
    char value[512];
    snprintf(value, sizeof value, "%llu batches, %llu records, %llu handed to relay",
        (unsigned long long)s.batches, (unsigned long long)s.samples, (unsigned long long)s.fed);
    SwText key = text("receive"), val = text(value); h->write_row(h->host_context, sink, &key, &val);
    snprintf(value, sizeof value, "%s; K=%lld (%s)", s.kKnown ? "known" : "unknown", (long long)s.k, webmap::source_name(s));
    key = text("alignment"); val = text(value); h->write_row(h->host_context, sink, &key, &val);
    snprintf(value, sizeof value, "%s; %u matched, %u bad, %zu moving",
        webmap::trusted(s) ? "in use" : !s.kKnown ? "waiting for K" : "refused (vehicles do not match)",
        (unsigned)webmap::recent(s.matched, s.nowT), (unsigned)webmap::recent(s.badRecent, s.nowT), s.matchedMoving.size());
    key = text("trust"); val = text(value); h->write_row(h->host_context, sink, &key, &val);
    snprintf(value, sizeof value, "%llu ok, %llu bad, %llu uncertain", (unsigned long long)s.matchOk,
        (unsigned long long)s.matchBad, (unsigned long long)s.matchBand);
    key = text("verification"); val = text(value); h->write_row(h->host_context, sink, &key, &val);
    SwExternalCounters ext{}; ext.size = sizeof ext; h->get_external_counters(h->host_context, &ext);
    snprintf(value, sizeof value, "%llu accepted, %llu stale, %llu returned to native", (unsigned long long)ext.samples,
        (unsigned long long)ext.stale, (unsigned long long)ext.handback);
    key = text("relay"); val = text(value); h->write_row(h->host_context, sink, &key, &val);
    snprintf(value, sizeof value, "%u vehicles; %s", (unsigned)s.kindOf.size(), s.kindsKnown ? "list received" : "no kind list");
    key = text("kinds"); val = text(value); h->write_row(h->host_context, sink, &key, &val);
}
void SWMOD_CALL config(void* p, const SwConfigChange* change) {
    if (!p || !change || change->size < sizeof(SwConfigChange) || !change->key.data) return;
    Context& c = *static_cast<Context*>(p); std::string key(change->key.data, change->key.bytes); bool v = change->value != 0;
    if (key == "addonPoses") c.state.cfgPoses = v;
    else if (key == "addonMissile") c.state.cfgMissile = v;
    else if (key == "addonShip") c.state.cfgShip = v;
    else if (key == "addonTank") c.state.cfgTank = v;
    else if (key == "addonSub") c.state.cfgSub = v;
    else if (key == "addonAir") c.state.cfgAir = v;
    else if (key == "addonOther") c.state.cfgOther = v;
}
}

extern "C" SWMOD_EXPORT SwResult SWMOD_CALL swmod_init(const SwHostApi* host, SwModApi* out) {
    if (!host || !out || host->size < sizeof(SwHostApi) || out->size < sizeof(SwModApi) ||
        host->abi_major != SWMOD_ABI_MAJOR || host->abi_minor < SWMOD_ABI_MINOR ||
        (host->capabilities & SWMOD_CAP_EXTERNAL) == 0 ||
        !host->register_command || !host->register_config || !host->register_status_row ||
        !host->get_world_tick || !host->put_external || !host->drop_external || !host->drop_all_external)
        return SWMOD_E_ABI;
    try {
        Context* c = new Context(); c->host = host;
        const char* commands[] = { "addon.poses", "addon.kinds" };
        for (const char* q : commands) { SwText t = text(q); SwResult r = host->register_command(host->host_context, &t); if (r != SWMOD_OK) { delete c; return r; } }
        const SwResult configs[] = {
            config_def(host, host->host_context, "addonPoses", "Use WebMap positions", "WebMap の位置を使う", "Use WebMap vehicle positions after they match the game stream. Vehicles without a native template are rejected until a game pose arrives.", "ゲームの送信と照合が取れたあと、WebMap の車両位置を使います。ゲーム本来の姿勢のひな形がまだ無い車両は、姿勢が届くまで受け付けません。", 1),
            config_def(host, host->host_context, "addonMissile", "Missiles", "ミサイル", "Use external positions for vehicles classified as missiles.", "ミサイルと判定された車両に外部の位置を使います。", 1),
            config_def(host, host->host_context, "addonShip", "Ships", "船", "Use external positions for ships.", "船に外部の位置を使います。", 0),
            config_def(host, host->host_context, "addonTank", "Tanks", "戦車", "Use external positions for tanks; this currently covers the hull pose.", "戦車に外部の位置を使います。現在は車体の姿勢が対象です。", 0),
            config_def(host, host->host_context, "addonSub", "Submarines", "潜水艦", "Use external positions for submarines.", "潜水艦に外部の位置を使います。", 0),
            config_def(host, host->host_context, "addonAir", "Aircraft", "航空機", "Use external positions for aircraft.", "航空機に外部の位置を使います。", 0),
            config_def(host, host->host_context, "addonOther", "Other vehicles", "そのほか", "Use external positions for unclassified vehicles. Until a kind list arrives, all vehicles are Other.", "種類の一覧が届くまでは全車両を「そのほか」として扱います。MapViewer を使わない場合は有効にしてください。", 0)
        };
        for (SwResult r : configs) if (r != SWMOD_OK) { delete c; return r; }
        const SwResult rows[] = {
            status_row(host, host->host_context, "receive", "Input", "受信"),
            status_row(host, host->host_context, "alignment", "Alignment", "時刻合わせ"),
            status_row(host, host->host_context, "trust", "Trust", "信頼"),
            status_row(host, host->host_context, "verification", "Verification", "照合"),
            status_row(host, host->host_context, "relay", "Relay source", "中継元"),
            status_row(host, host->host_context, "kinds", "Vehicle kinds", "車両の種類")
        };
        for (SwResult r : rows) if (r != SWMOD_OK) { delete c; return r; }
        SwModApi a{}; a.size = sizeof a; a.required_major = SWMOD_ABI_MAJOR; a.required_minor = SWMOD_ABI_MINOR;
        a.mod_id = text("webmap"); a.name = text("WebMap"); a.version = text("1.0.0"); a.mod_context = c;
        a.shutdown = shutdown; a.on_game_pose = game_pose; a.on_vehicle_removed = removed; a.on_world_reset = world_reset;
        a.on_tick = tick; a.on_ipc = ipc; a.on_status = status; a.on_config = config;
        *out = a; return SWMOD_OK;
    } catch (...) { return SWMOD_E_INTERNAL; }
}
