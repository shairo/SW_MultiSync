#include <cstdio>
#include <cstring>
#include "../../src/hook/modhost.h"

namespace {
struct Probe { const SwHostApi* host = nullptr; SwResult initPhase = 0, appearance = 0; int configCalls = 0; uint32_t configReason = 0; double configValue = -1; };
Probe a, b, duplicate, wrongVersion;
int failures = 0;
void check(bool ok, const char* what) { printf("  %-46s %s\n", what, ok ? "ok" : "FAIL"); if (!ok) ++failures; }
SwText text(const char* s) { return SwText{ sizeof(SwText), (uint32_t)std::strlen(s), s }; }
SwResult field(const SwHostApi* h, void* ctx, SwWriteSink* sink, const char* key, int64_t value) {
    SwValue v{}; v.size = sizeof v; v.type = SWMOD_VALUE_I64; v.i64 = value; SwText k = text(key);
    return h->write_field(ctx, sink, &k, &v);
}
SwResult register_common(const SwHostApi* h, const char* command, const char* config, const char* row) {
    SwText c = text(command); SwResult r = h->register_command(h->host_context, &c); if (r != SWMOD_OK) return r;
    SwConfigDef d{}; d.size = sizeof d; d.type = SWMOD_CFG_BOOL; d.flags = SWMOD_CFG_SHOW;
    d.key = text(config); d.label_en = text("Enabled"); d.label_ja = text("有効");
    d.help_en = text("probe"); d.help_ja = text("検査用"); d.legacy_root_key = SwText{ sizeof(SwText), 0, nullptr };
    d.default_value = 0; d.min_value = 0; d.max_value = 1;
    r = h->register_config(h->host_context, &d); if (r != SWMOD_OK) return r;
    SwStatusRow sr{}; sr.size = sizeof sr; sr.key = text(row); sr.label_en = text("State"); sr.label_ja = text("状態");
    return h->register_status_row(h->host_context, &sr);
}
void SWMOD_CALL shutdown(void*) {}
void SWMOD_CALL config(void* p, const SwConfigChange* c) {
    Probe* q = (Probe*)p; ++q->configCalls; q->configReason = c->reason; q->configValue = c->value;
}
void SWMOD_CALL status(void* p, SwWriteSink* sink) {
    Probe* q = (Probe*)p; field(q->host, q->host->host_context, sink, "calls", q->configCalls);
}
SwResult SWMOD_CALL ipc(void* p, const SwIpcRequest* req) {
    Probe* q = (Probe*)p; std::string line(req->line.data, req->line.bytes); double op = 0; json::get_num(line.c_str(), "op", op);
    SwExternalPose pose{}; pose.size = sizeof pose; pose.vehicle_id = 77; pose.tick = op == 2 ? 5 : op == 3 ? 7 : 2;
    pose.gap_ticks = 5; pose.position_m[0] = op; pose.native_q[3] = 1;
    SwResult r = SWMOD_OK;
    if (op == 1 || op == 2 || op == 3) r = q->host->put_external(q->host->host_context, &pose);
    else if (op == 4) r = q->host->drop_external(q->host->host_context, pose.vehicle_id);
    else if (op == 5) r = q->host->set_appearance(q->host->host_context, nullptr);
    else if (op == 6) r = q->host->drop_all_external(q->host->host_context);
    return field(q->host, q->host->host_context, req->reply, "result", r);
}
SwResult init_probe(const SwHostApi* h, SwModApi* out, Probe* q, const char* id, const char* command,
                    const char* configKey, const char* row, bool wrong = false) {
    if (!h || h->size < sizeof(SwHostApi) || h->abi_major != SWMOD_ABI_MAJOR || !out || out->size < sizeof(SwModApi)) return SWMOD_E_ABI;
    q->host = h;
    SwExternalPose pose{}; pose.size = sizeof pose; pose.vehicle_id = 77; pose.tick = 1; pose.native_q[3] = 1;
    q->initPhase = h->put_external(h->host_context, &pose);
    SwResult r = register_common(h, command, configKey, row); if (r != SWMOD_OK) return r;
    SwModApi m{}; m.size = sizeof m; m.required_major = wrong ? SWMOD_ABI_MAJOR + 1 : SWMOD_ABI_MAJOR;
    m.required_minor = SWMOD_ABI_MINOR; m.mod_id = text(id); m.name = text(id); m.version = text("1.0.0"); m.mod_context = q;
    m.shutdown = shutdown; m.on_ipc = ipc; m.on_status = status; m.on_config = config; *out = m;
    return SWMOD_OK;
}
SwResult SWMOD_CALL init_a(const SwHostApi* h, SwModApi* o) { return init_probe(h, o, &a, "testa", "test.a", "enabled", "state"); }
SwResult SWMOD_CALL init_b(const SwHostApi* h, SwModApi* o) { return init_probe(h, o, &b, "testb", "test.b", "enabled", "state"); }
SwResult SWMOD_CALL init_duplicate_id(const SwHostApi* h, SwModApi* o) { return init_probe(h, o, &duplicate, "testa", "test.dup", "enabled", "state"); }
SwResult SWMOD_CALL init_duplicate_command(const SwHostApi* h, SwModApi* o) { return init_probe(h, o, &duplicate, "testdup", "test.a", "enabled", "state"); }
SwResult SWMOD_CALL init_wrong_version(const SwHostApi* h, SwModApi* o) { return init_probe(h, o, &wrongVersion, "testver", "test.ver", "enabled", "state", true); }

void native(relay18::State& relay, uint32_t tick) {
    uint8_t body[52] = {}; body[0] = 1; uint32_t id = 77; memcpy(body + 1, &id, 4);
    uint16_t x = 5, bc = 1, heavy = 0; memcpy(body + 5, &x, 2); memcpy(body + 8, &bc, 2); memcpy(body + 10, &heavy, 2);
    float q[4] = { 0, 0, 0, 1 }; memcpy(body + 12, q, 16); double pos[3] = { (double)tick, 0, 0 }; memcpy(body + 28, pos, 24);
    rec::Entry18 e{ 77, 5, 0, 1, 0, 0, 52 }; relay18::observe(relay, 123, tick, body, &e, 1);
}
double reply_num(const std::string& s, const char* k) { double x = -999; json::get_num(s.c_str(), k, x); return x; }
}

int main() {
    relay18::State relay; modhost::Host host(relay); host.set_world_tick(10);
    check(host.load(init_a) == SWMOD_OK, "register MOD");
    check(a.initPhase == SWMOD_E_PHASE, "runtime call during registration rejected");
    check(a.configCalls == 1 && a.configReason == SWMOD_CFG_INITIAL && a.configValue == 0, "initial config notification");
    check(host.load(init_duplicate_id) == SWMOD_E_CONFLICT, "duplicate MOD name rejected");
    check(host.load(init_duplicate_command) == SWMOD_E_CONFLICT, "duplicate command rejected");
    check(host.load(init_wrong_version) == SWMOD_E_ABI, "ABI major mismatch rejected");
    check(host.load(init_b) == SWMOD_OK, "second MOD registered");
    check(host.set_config("testa.enabled", 1) == SWMOD_OK && a.configCalls == 2 &&
          a.configReason == SWMOD_CFG_SET && a.configValue == 1, "setting change notification");
    SwWorldTick outside{}; outside.size = sizeof outside;
    check(host.api.get_world_tick(host.api.host_context, &outside) == SWMOD_E_PHASE,
          "call outside callback rejected");
    SwText lateCommand = text("late.command");
    check(host.api.register_command(host.api.host_context, &lateCommand) == SWMOD_E_PHASE,
          "registration outside init rejected");
    SwExternalPose outsidePose{}; outsidePose.size = sizeof outsidePose;
    check(host.api.put_external(host.api.host_context, &outsidePose) == SWMOD_E_PHASE,
          "world mutation outside callback rejected");

    native(relay, 1);
    std::string r = host.ipc("{\"cmd\":\"test.a\",\"op\":1}");
    check((int)reply_num(r, "result") == SWMOD_OK && relay.srcs[77].extOwner == 1, "external sample accepted with owner");
    r = host.ipc("{\"cmd\":\"test.b\",\"op\":3}");
    check((int)reply_num(r, "result") == SWMOD_E_CONFLICT && relay.srcs[77].extOwner == 1, "other MOD cannot take owned source");
    r = host.ipc("{\"cmd\":\"test.b\",\"op\":4}");
    check(relay.srcs[77].extTick == 2 && relay.srcs[77].extOwner == 1, "other MOD cannot drop owned source");
    r = host.ipc("{\"cmd\":\"test.a\",\"op\":5}");
    check((int)reply_num(r, "result") == SWMOD_E_UNSUPPORTED, "unimplemented capability rejected");
    r = host.ipc("{\"cmd\":\"test.a\",\"op\":4}");
    check(relay.srcs[77].extTick == 0 && relay.srcs[77].hist.n == 0, "owner can drop external source");
    native(relay, 6);
    r = host.ipc("{\"cmd\":\"test.b\",\"op\":3}");
    check((int)reply_num(r, "result") == SWMOD_OK && relay.srcs[77].extOwner == 2, "source accepted after owner drop");
    r = host.ipc("{\"cmd\":\"test.b\",\"op\":6}");
    check(relay.srcs[77].extTick == 0, "drop all is owner scoped");
    check(host.status_data("testa").find("\"calls\":2") != std::string::npos, "status sink accepts declared field");

    if (failures) { printf("RESULT: FAIL (%d checks)\n", failures); return 2; }
    printf("RESULT: ok\n"); return 0;
}
