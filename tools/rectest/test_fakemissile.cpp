#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include "../../src/hook/pluginhost.h"
#include "../../plugins/webmap/fake_orders_api.h"

namespace {
struct Module {
    HMODULE handle = nullptr;
    SwPluginDescribe describe = nullptr;
    SwPluginInit init = nullptr;
    ~Module() { if (handle) FreeLibrary(handle); }
};
int failures = 0;

void check(bool ok, const char* what) {
    std::printf("  %-72s %s\n", what, ok ? "ok" : "FAIL"); if (!ok) ++failures;
}
bool write_bytes(const std::string& path, const std::string& bytes) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(bytes.data(), (std::streamsize)bytes.size());
    return (bool)f;
}
std::string read_bytes(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}
std::wstring wide_path(const std::string& path) {
    int count = MultiByteToWideChar(CP_ACP, 0, path.c_str(), -1, nullptr, 0);
    if (count <= 1) return {};
    std::wstring result((size_t)count, L'\0');
    MultiByteToWideChar(CP_ACP, 0, path.c_str(), -1, result.data(), count);
    result.pop_back();
    return result;
}
std::string text_value(const SwText& value) {
    return value.data && value.bytes ? std::string(value.data, value.bytes) : std::string();
}
bool open_module(const char* path, Module& out) {
    out.handle = LoadLibraryA(path); if (!out.handle) return false;
    out.describe = reinterpret_cast<SwPluginDescribe>(GetProcAddress(out.handle, "swplugin_describe"));
    out.init = reinterpret_cast<SwPluginInit>(GetProcAddress(out.handle, "swplugin_init"));
    return out.describe && out.init;
}
bool load_module(pluginhost::Host& host, Module& module, const char* path,
                 const std::string& configPath, pluginhost::Metadata& metadata) {
    if (!open_module(path, module)) return false;
    SwPluginInfo info{}; info.size = sizeof info;
    if (module.describe(&info) != SWPLUGIN_OK || info.size < sizeof info) return false;
    metadata.id = text_value(info.id); metadata.name = text_value(info.name);
    metadata.version = { info.version.major, info.version.minor, info.version.patch };
    metadata.versionText = pluginhost::version_text(metadata.version); metadata.file = path;
    metadata.requiredMajor = info.required_major; metadata.requiredMinor = info.required_minor;
    metadata.requiredCapabilities = info.required_capabilities;
    for (uint32_t i = 0; i < info.dependency_count; ++i) {
        const SwPluginDependency& input = info.dependencies[i];
        pluginhost::Dependency dep; dep.id = text_value(input.id);
        dep.minimum = { input.minimum_version.major, input.minimum_version.minor, input.minimum_version.patch };
        dep.optional = (input.flags & SWPLUGIN_DEP_OPTIONAL) != 0;
        if (dep.id == "webmap" && metadata.id == "fakemissile") {
            dep.resolved = true; dep.actualVersion = "1.2.0";
        }
        metadata.dependencies.push_back(std::move(dep));
    }
    const std::wstring wideConfigPath = wide_path(configPath);
    return !wideConfigPath.empty() && host.load(metadata, module.init, wideConfigPath) == SWPLUGIN_OK;
}
SwWorldTick world(uint32_t tick, uint64_t generation = 1) {
    SwWorldTick event{}; event.size = sizeof event; event.tick = tick; event.generation = generation; event.known = 1; return event;
}
bool tick(pluginhost::Host& host, uint32_t value, uint64_t generation = 1) {
    SwWorldTick event = world(value, generation); return host.dispatch_tick(event) == SWPLUGIN_OK;
}
bool tick_unknown(pluginhost::Host& host, uint32_t value, uint64_t generation = 1) {
    SwWorldTick event = world(value, generation); event.known = 0;
    return host.dispatch_tick(event) == SWPLUGIN_OK;
}
bool batch(pluginhost::Host& host, uint32_t now, uint32_t tc, const std::string& lists,
           uint32_t ep = 1, uint64_t generation = 1) {
    tick(host, now, generation);
    std::string line = "{\"cmd\":\"addon.poses\",\"ep\":" + std::to_string(ep) +
        ",\"tc\":" + std::to_string(tc) + ",\"data\":[]" + lists + "}";
    std::string response = host.ipc(line.c_str()); bool ok = false;
    json::get_bool(response.c_str(), "ok", ok);
    if (!ok) std::printf("  addon.poses returned: %s\n", response.c_str());
    tick(host, now, generation);
    return ok;
}
const appearance::Rule* rule(const relay18::State& state, uint32_t id) {
    auto it = state.appearances.rules.find(id);
    return it == state.appearances.rules.end() ? nullptr : &it->second;
}
double number(const std::string& object, const char* key, double fallback = -1) {
    double value = fallback; json::get_num(object.c_str(), key, value); return value;
}
std::string status_data(pluginhost::Host& host, const char* id) {
    for (auto& slot : host.slots) if (slot->meta.id == id) return host.status(*slot).data;
    return "{}";
}
pluginhost::Slot* slot(pluginhost::Host& host, const char* id) {
    for (auto& candidate : host.slots) if (candidate->meta.id == id) return candidate.get();
    return nullptr;
}
std::string data_text(pluginhost::Host& host, const char* id, const char* key) {
    std::string data = status_data(host, id), value;
    json::get_str(data.c_str(), key, value); return value;
}
double data_number(pluginhost::Host& host, const char* id, const char* key) {
    return number(status_data(host, id), key);
}
bool data_bool(pluginhost::Host& host, const char* id, const char* key) {
    std::string data = status_data(host, id); bool value = false;
    json::get_bool(data.c_str(), key, value); return value;
}
std::string row_value(pluginhost::Host& host, const char* id, const char* key) {
    for (auto& candidate : host.slots) if (candidate->meta.id == id) {
        auto status = host.status(*candidate);
        auto found = status.rowValues.find(key); return found == status.rowValues.end() ? std::string() : found->second;
    }
    return {};
}
SwResult SWPLUGIN_CALL failing_read(void*, uint64_t, WmFakeOrdersSnapshotV1*, WmFakeOrderV1*, uint32_t) {
    return SWPLUGIN_E_INTERNAL;
}
const WmFakeOrdersApiV1 kFailingFakeOrdersApi{ sizeof(WmFakeOrdersApiV1), 0, failing_read };
std::string list_ids(size_t count) {
    std::string out = ",\"fk\":[";
    for (size_t i = 0; i < count; ++i) { if (i) out += ','; out += std::to_string(10000 + i); }
    out += ']'; return out;
}
}

int main(int argc, char** argv) {
    if (argc != 4) { std::puts("usage: test_fakemissile <webmap.dll> <fakemissile.dll> <isolated-fakemissile.ini>"); return 2; }
    const std::string fakeIni = argv[3];
    const std::string webmapIni = fakeIni + ".webmap";
    const bool fixtureReady = write_bytes(fakeIni, "# isolated FakeMissile test\r\ntrailM = 7.25\r\n") &&
                              write_bytes(webmapIni, "# isolated WebMap test\r\n");
    check(fixtureReady, "isolated INI fixtures are prepared before loading the plug-ins");
    Module webmapModule, fakeModule;
    relay18::State relay; pluginhost::Host host(relay);
    pluginhost::Metadata webmap, fake;
    const bool webmapLoaded = load_module(host, webmapModule, argv[1], webmapIni, webmap);
    check(webmapLoaded &&
          webmap.id == "webmap" && webmap.versionText == "1.2.0" && webmap.requiredMinor == 0,
          "WebMap 1.2.0 loads with server ABI 1.0 and publishes fake_orders");
    const bool fakeLoaded = load_module(host, fakeModule, argv[2], fakeIni, fake);
    check(fakeLoaded &&
          fake.id == "fakemissile" && fake.versionText == "1.1.0" && fake.requiredMinor == 1 &&
          fake.dependencies.size() == 1 && fake.dependencies[0].id == "webmap" &&
          fake.dependencies[0].minimum.major == 1 && fake.dependencies[0].minimum.minor == 0,
          "FakeMissile 1.1.0 declares ABI 1.1 and required webmap >= 1.0.0");
    if (!webmapLoaded || !fakeLoaded || host.slots.size() != 2) {
        std::puts("RESULT: FAIL (plugin load)"); return 2;
    }
    check(host.config_value("fakemissile.enabled", -1) == 1 &&
          host.config_value("fakemissile.parkUnderShip", -1) == 1 &&
          host.config_value("fakemissile.parkDepthM", -1) == 300 &&
          host.config_value("fakemissile.trailM", -1) == 7.25 &&
          host.config_value("fakemissile.staleTicks", -1) == 300 &&
          host.configs.count("fakemissile.standbyDepthM") == 0,
          "isolated INI applies trailM while omitted settings use defaults and retired standbyDepthM is absent");

    tick(host, 100);
    check(batch(host, 100, 40,
        ",\"al\":[[1000,2000]],\"pk\":[[1000,3000]],\"fk\":[1000]"),
        "WebMap accepts all three order lists in one batch");
    const appearance::Rule* selected = rule(relay, 1000);
    check(selected && selected->mode == SWPLUGIN_VIEW_FOLLOW && selected->target == 2000 &&
          selected->trail == 7.25 && selected->expiresTick == 401,
          "alias takes precedence over park and standby; K is not an activation gate");
    const uint64_t selectedRevision = selected ? selected->revision : 0;
    SwGamePose notification{}; notification.size = sizeof notification; notification.vehicle_id = 1000;
    notification.peer_id = 7; notification.tick = 100; notification.x_ticks = 5;
    notification.body_count = 1; notification.native_q[3] = 1;
    host.dispatch_game_pose(notification);
    const appearance::Rule* afterNotification = rule(relay, 1000);
    check(afterNotification && afterNotification->revision == selectedRevision && afterNotification->target == 2000,
          "game pose notifications do not alter FakeMissile order ownership");
    std::string webmapState = status_data(host, "webmap");
    check(number(webmapState, "offsetKnown") == 0,
          "FakeMissile applies a received order while WebMap K remains unknown");
    check(data_text(host, "fakemissile", "providerState") == "ready" &&
          data_text(host, "fakemissile", "orderState") == "current" &&
          data_number(host, "fakemissile", "followOrders") == 1 &&
          row_value(host, "fakemissile", "state") == "補正中" &&
          row_value(host, "fakemissile", "orders").find("追従 1 件") != std::string::npos,
          "typed diagnostics and human-readable rows report the same active alias order");

    check(batch(host, 101, 41, ",\"al\":[[1001,2001]],\"pk\":[[1001,3001]]"),
          "omitted fk is parsed as an empty replacement list");
    check(rule(relay, 1001) && relay.appearances.rules.size() == 1,
          "each accepted partial batch replaces all three lists");
    check(batch(host, 102, 42, ",\"al\":[],\"fk\":[],\"pk\":[]") && relay.appearances.rules.empty(),
          "three empty arrays clear the previous order snapshot");
    check(data_text(host, "fakemissile", "orderState") == "current" &&
          data_number(host, "fakemissile", "followOrders") == 0 &&
          data_number(host, "fakemissile", "parkOrders") == 0 &&
          data_number(host, "fakemissile", "standbyOrders") == 0,
          "an accepted empty bundle is current with zero candidate counts");

    check(batch(host, 103, 43, ",\"al\":[[1002,2002],[1002,2002]]"),
          "identical duplicate alias entries are accepted");
    check(relay.appearances.rules.size() == 1 && rule(relay, 1002) && rule(relay, 1002)->target == 2002,
          "identical duplicates fold to one rule");
    check(batch(host, 104, 44, ",\"al\":[[1002,2002],[1002,2003]]"),
          "malformed fake orders do not fail the unrelated addon.poses command");
    std::string diagnostics = status_data(host, "webmap");
    check(relay.appearances.rules.empty() && number(diagnostics, "fakeOrdersInvalid") >= 1,
          "conflicting duplicates clear all fake orders and increment invalid diagnostics");

    check(batch(host, 105, 45, list_ids(128)) && relay.appearances.rules.size() == 128,
          "the 128 vehicle union limit is accepted");
    check(batch(host, 106, 46, list_ids(129)) && relay.appearances.rules.empty(),
          "the 129 vehicle union is rejected and clears the snapshot");

    check(batch(host, 200, 50, ",\"al\":[[1500,2500]]", 2),
          "a new ep replaces the previous snapshot");
    check(batch(host, 201, 49, ",\"al\":[[1501,2501]]", 2),
          "a delayed tc batch remains a successful no-op for addon.poses");
    check(relay.appearances.rules.size() == 1 && rule(relay, 1500) && !rule(relay, 1501),
          "same-ep delayed tc cannot replace accepted FakeMissile orders");

    const char* wmKinds[] = { "addonMissile", "addonDrone", "addonShip", "addonTank", "addonSub", "addonAir", "addonOther" };
    bool allOff = true;
    for (const char* key : wmKinds) allOff = allOff && host.set_config(std::string("webmap.") + key, 0) == SWPLUGIN_OK;
    check(allOff && batch(host, 202, 51, ",\"fk\":[1502]", 2) && rule(relay, 1502),
          "WebMap position feeds can all be off while FakeMissile orders remain active");

    bool stopped = host.set_config("fakemissile.enabled", 0) == SWPLUGIN_OK && relay.appearances.rules.empty();
    std::string stoppedData = status_data(host, "fakemissile");
    check(stopped && number(stoppedData, "standbyOrders") == 1 && number(stoppedData, "appliedVehicles") == 0 &&
          row_value(host, "fakemissile", "state") == "停止" &&
          row_value(host, "fakemissile", "orders").find("待機位置で待機 1 件") != std::string::npos,
          "disabling FakeMissile immediately clears its owned rules while candidate counts remain independent");
    check(host.set_config("fakemissile.enabled", 1) == SWPLUGIN_OK && tick(host, 203) && rule(relay, 1502),
          "re-enabling FakeMissile reapplies the latest snapshot on the next tick");

    check(batch(host, 204, 52, ",\"pk\":[[1800,2800]],\"fk\":[1800]", 2),
          "pk and fk lists are accepted together without an alias");
    const appearance::Rule* parked = rule(relay, 1800);
    check(parked && parked->mode == SWPLUGIN_VIEW_FOLLOW && parked->target == 2800 &&
          parked->worldOffset[0] == 0 && parked->worldOffset[1] == -300 && parked->worldOffset[2] == 0 &&
          parked->position[0] == 0 && parked->position[1] == 0 && parked->position[2] == 0,
          "pk outranks fk and uses the default 300 m offset only on the world-down axis");
    check(host.set_config("fakemissile.parkUnderShip", 0) == SWPLUGIN_OK && tick(host, 204),
          "turning off parkUnderShip reconciles the existing serial");
    const appearance::Rule* standby = rule(relay, 1800);
    check(standby && standby->mode == SWPLUGIN_VIEW_SELF_OFFSET && standby->target == 0 &&
          standby->position[0] == 0 && standby->position[1] == -300 && standby->position[2] == 0 &&
          standby->worldOffset[0] == 0 && standby->worldOffset[1] == 0 && standby->worldOffset[2] == 0,
          "disabling parkUnderShip selects fk from the same serial with the default 300 m vertical offset");
    check(host.set_config("fakemissile.parkDepthM", 325.5) == SWPLUGIN_OK && tick(host, 204),
          "changing shared park depth reconciles the same serial");
    standby = rule(relay, 1800);
    check(standby && standby->position[0] == 0 && standby->position[1] == -325.5 && standby->position[2] == 0,
          "the configured 325.5 m depth updates fk while preserving the other position axes");
    check(host.set_config("fakemissile.parkUnderShip", 1) == SWPLUGIN_OK && tick(host, 204),
          "turning parkUnderShip back on reselects pk from the same serial");
    parked = rule(relay, 1800);
    check(parked && parked->mode == SWPLUGIN_VIEW_FOLLOW && parked->target == 2800 &&
          parked->worldOffset[0] == 0 && parked->worldOffset[1] == -325.5 && parked->worldOffset[2] == 0,
          "the configured 325.5 m shared depth also updates pk on the world-down axis");

    check(host.set_config("fakemissile.parkUnderShip", 0) == SWPLUGIN_OK &&
          batch(host, 205, 53, ",\"pk\":[[1801,2801]]", 2) && !rule(relay, 1801),
          "pk-only orders are omitted while parkUnderShip is off");
    check(host.set_config("fakemissile.parkUnderShip", 1) == SWPLUGIN_OK && tick(host, 205) &&
          rule(relay, 1801) && rule(relay, 1801)->mode == SWPLUGIN_VIEW_FOLLOW,
          "re-enabling parkUnderShip reselects pk without a new serial");
    check(batch(host, 206, 54, ",\"fk\":[1802]", 2), "fk-only order is accepted");
    const appearance::Rule* fkOnly = rule(relay, 1802);
    check(fkOnly && fkOnly->mode == SWPLUGIN_VIEW_SELF_OFFSET &&
          fkOnly->position[0] == 0 && fkOnly->position[1] == -325.5 && fkOnly->position[2] == 0,
          "fk-only uses the shared configured depth even when parkUnderShip is on");

    check(host.set_config("fakemissile.staleTicks", 1) == SWPLUGIN_OK &&
          batch(host, 300, 60, ",\"fk\":[1600]", 2) && rule(relay, 1600) &&
          tick(host, 301) && rule(relay, 1600),
          "staleTicks keeps a batch valid through its inclusive age");
    check(tick(host, 302) && !rule(relay, 1600),
          "same-batch expiry clears the rule at receivedTick + staleTicks + 1");
    check(data_text(host, "fakemissile", "orderState") == "expired" &&
          data_number(host, "fakemissile", "appliedVehicles") == 0 &&
          row_value(host, "fakemissile", "state") == "期限切れ",
          "expiry is reflected in typed status and the human-readable state row");

    check(batch(host, 303, 61, ",\"al\":[[1700,2700]]", 2) && rule(relay, 1700),
          "an alias order is active before target despawn");
    SwVehicleRemoved removed{}; removed.size = sizeof removed; removed.scope = SWPLUGIN_REMOVE_WORLD; removed.vehicle_id = 2700;
    host.dispatch_removed(removed); tick(host, 304);
    check(!rule(relay, 1700), "world target removal deletes dependent fake order and appearance rule");
    check(number(status_data(host, "webmap"), "fakeOrdersDespawn") == 1,
          "fakeOrdersDespawn counts removed orders rather than despawn events");

    check(host.set_config("fakemissile.staleTicks", 300) == SWPLUGIN_OK &&
          batch(host, 305, 62, ",\"fk\":[1900]", 2) && rule(relay, 1900),
          "long-lived order is active before provider failure injection");
    pluginhost::Slot* webmapSlot = slot(host, "webmap");
    pluginhost::Interface* fakeOrders = nullptr;
    if (webmapSlot) for (pluginhost::Interface& iface : webmapSlot->interfaces)
        if (iface.name == "fake_orders") { fakeOrders = &iface; break; }
    const void* originalFakeOrdersTable = fakeOrders ? fakeOrders->table : nullptr;
    if (fakeOrders) fakeOrders->table = &kFailingFakeOrdersApi;
    bool failedReadTick = fakeOrders && tick(host, 306) && !rule(relay, 1900) &&
        data_text(host, "fakemissile", "providerState") == "error" &&
        row_value(host, "fakemissile", "state") == "取得不全";
    check(failedReadTick, "a failing fake_orders provider read clears owned rules and reports typed failure");
    if (fakeOrders) fakeOrders->table = originalFakeOrdersTable;
    check(fakeOrders && tick(host, 306) && rule(relay, 1900) &&
          data_text(host, "fakemissile", "providerState") == "ready" &&
          data_text(host, "fakemissile", "orderState") == "current",
          "restoring the provider recovers the same serial and reapplies its orders");

    SwAppearance competing{}; competing.size = sizeof competing; competing.vehicle_id = 1901;
    competing.mode = SWPLUGIN_VIEW_SELF_OFFSET; competing.expires_tick = 1000;
    competing.transform.size = sizeof(SwTransform); competing.transform.q_xyzw[3] = 1.0f;
    competing.transform.position_m[0] = 1.0;
    const SwResult competingClaim = appearance::set_rule(relay.appearances, 99, "other-owner", &competing);
    check(competingClaim == SWPLUGIN_OK && batch(host, 307, 63, ",\"fk\":[1901]", 2),
          "a competing owner can hold the vehicle before FakeMissile retries");
    std::string conflictData = status_data(host, "fakemissile");
    const appearance::Rule* competingRule = rule(relay, 1901);
    check(data_bool(host, "fakemissile", "applyFailed") && number(conflictData, "errors") >= 1 &&
          row_value(host, "fakemissile", "state") == "失敗あり" &&
          competingRule && competingRule->ownerSlot == 99,
          "ownership conflict sets applyFailed and increments cumulative errors without taking the rule");
    // Same tick as the conflict, so the retry schedule the checks below rely on (tick 322) does not move.
    check(batch(host, 307, 64, ",\"al\":[],\"fk\":[],\"pk\":[]", 2) &&
          !data_bool(host, "fakemissile", "applyFailed") && row_value(host, "fakemissile", "state") != "失敗あり" &&
          data_number(host, "fakemissile", "appliedVehicles") == 0 && data_number(host, "fakemissile", "errors") >= 1,
          "an empty bundle after a failure leaves nothing to apply, so applyFailed clears (errors stay cumulative)");
    check(batch(host, 307, 65, ",\"fk\":[1901]", 2) && data_bool(host, "fakemissile", "applyFailed") &&
          competingRule && rule(relay, 1901) && rule(relay, 1901)->ownerSlot == 99,
          "the order coming back hits the same conflict and sets applyFailed again");
    appearance::drop_owner(relay.appearances, 99);
    check(tick(host, 322) && rule(relay, 1901) &&
          rule(relay, 1901)->ownerId == "fakemissile" &&
          !data_bool(host, "fakemissile", "applyFailed") &&
          data_number(host, "fakemissile", "errors") >= 1,
          "FakeMissile retries after the other owner releases the vehicle and keeps its cumulative error count");
    auto registered = relay.appearances.rules.find(1901);
    const bool transferred = registered != relay.appearances.rules.end();
    if (transferred) { registered->second.ownerSlot = 99; registered->second.ownerId = "other-owner"; }
    const bool clearFailed = transferred && host.set_config("fakemissile.enabled", 0) == SWPLUGIN_OK;
    std::string clearFailureData = status_data(host, "fakemissile");
    check(clearFailed && data_bool(host, "fakemissile", "applyFailed") &&
          number(clearFailureData, "errors") >= 2 && number(clearFailureData, "appliedVehicles") == 1 &&
          row_value(host, "fakemissile", "state") == "失敗あり",
          "a failed CLEAR keeps the applied count, sets applyFailed, and increments the cumulative error counter");
    appearance::drop_owner(relay.appearances, 99);
    check(host.set_config("fakemissile.enabled", 1) == SWPLUGIN_OK && tick(host, 323) &&
          rule(relay, 1901) && rule(relay, 1901)->ownerId == "fakemissile" &&
          !data_bool(host, "fakemissile", "applyFailed") && data_number(host, "fakemissile", "errors") >= 2,
          "successful reconciliation clears the failure flag but retains cumulative registration and CLEAR errors");
    check(tick_unknown(host, 324) && !rule(relay, 1901) &&
          data_text(host, "fakemissile", "providerState") == "waiting" &&
          data_number(host, "fakemissile", "appliedVehicles") == 0,
          "world disappearance clears owned rules and returns the provider to waiting");

    SwWorldReset reset{}; reset.size = sizeof reset; reset.generation = 2;
    host.dispatch_reset(reset); tick(host, 0, 2);
    check(relay.appearances.rules.empty(), "world generation reset clears both plugin order and appearance state");
    host.shutdown_all();
    if (failures) { std::printf("RESULT: FAIL (%d checks)\n", failures); return 1; }
    std::puts("RESULT: ok"); return 0;
}
