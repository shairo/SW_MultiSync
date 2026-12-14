#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <cstring>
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
            dep.resolved = true; dep.actualVersion = "1.1.0";
        }
        metadata.dependencies.push_back(std::move(dep));
    }
    return host.load(metadata, module.init, L"build\\fake_missile_dev\\missing\\plugin.ini") == SWPLUGIN_OK;
}
SwWorldTick world(uint32_t tick, uint64_t generation = 1) {
    SwWorldTick event{}; event.size = sizeof event; event.tick = tick; event.generation = generation; event.known = 1; return event;
}
bool tick(pluginhost::Host& host, uint32_t value, uint64_t generation = 1) {
    SwWorldTick event = world(value, generation); return host.dispatch_tick(event) == SWPLUGIN_OK;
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
std::string list_ids(size_t count) {
    std::string out = ",\"fk\":[";
    for (size_t i = 0; i < count; ++i) { if (i) out += ','; out += std::to_string(10000 + i); }
    out += ']'; return out;
}
}

int main(int argc, char** argv) {
    if (argc != 3) { std::puts("usage: test_fakemissile <webmap.dll> <fakemissile.dll>"); return 2; }
    Module webmapModule, fakeModule;
    relay18::State relay; pluginhost::Host host(relay);
    pluginhost::Metadata webmap, fake;
    check(load_module(host, webmapModule, argv[1], "build\\fake_missile_dev\\missing\\webmap.ini", webmap) &&
          webmap.id == "webmap" && webmap.versionText == "1.1.0" && webmap.requiredMinor == 0,
          "WebMap 1.1.0 loads with server ABI 1.0 and publishes fake_orders");
    check(load_module(host, fakeModule, argv[2], "build\\fake_missile_dev\\missing\\fakemissile.ini", fake) &&
          fake.id == "fakemissile" && fake.versionText == "1.0.0" && fake.requiredMinor == 1 &&
          fake.dependencies.size() == 1 && fake.dependencies[0].id == "webmap" &&
          fake.dependencies[0].minimum.major == 1 && fake.dependencies[0].minimum.minor == 0,
          "FakeMissile 1.0.0 declares ABI 1.1 and required webmap >= 1.0.0");
    if (host.slots.size() != 2) { std::puts("RESULT: FAIL (plugin load)"); return 2; }

    tick(host, 100);
    check(batch(host, 100, 40,
        ",\"al\":[[1000,2000]],\"pk\":[[1000,3000]],\"fk\":[1000]"),
        "WebMap accepts all three order lists in one batch");
    const appearance::Rule* selected = rule(relay, 1000);
    check(selected && selected->mode == SWPLUGIN_VIEW_FOLLOW && selected->target == 2000 &&
          selected->trail == 5 && selected->expiresTick == 401,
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

    check(batch(host, 101, 41, ",\"al\":[[1001,2001]],\"pk\":[[1001,3001]]"),
          "omitted fk is parsed as an empty replacement list");
    check(rule(relay, 1001) && relay.appearances.rules.size() == 1,
          "each accepted partial batch replaces all three lists");
    check(batch(host, 102, 42, ",\"al\":[],\"fk\":[],\"pk\":[]") && relay.appearances.rules.empty(),
          "three empty arrays clear the previous order snapshot");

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

    const char* wmKinds[] = { "addonMissile", "addonShip", "addonTank", "addonSub", "addonAir", "addonOther" };
    bool allOff = true;
    for (const char* key : wmKinds) allOff = allOff && host.set_config(std::string("webmap.") + key, 0) == SWPLUGIN_OK;
    check(allOff && batch(host, 202, 51, ",\"fk\":[1502]", 2) && rule(relay, 1502),
          "WebMap position feeds can all be off while FakeMissile orders remain active");

    check(host.set_config("fakemissile.enabled", 0) == SWPLUGIN_OK && relay.appearances.rules.empty(),
          "disabling FakeMissile clears only its owned rules");
    check(host.set_config("fakemissile.enabled", 1) == SWPLUGIN_OK && tick(host, 203) && rule(relay, 1502),
          "re-enabling FakeMissile reapplies the latest snapshot on the next tick");

    check(host.set_config("fakemissile.staleTicks", 1) == SWPLUGIN_OK &&
          batch(host, 300, 60, ",\"fk\":[1600]", 2) && rule(relay, 1600) &&
          tick(host, 301) && rule(relay, 1600),
          "staleTicks keeps a batch valid through its inclusive age");
    check(tick(host, 302) && !rule(relay, 1600),
          "same-batch expiry clears the rule at receivedTick + staleTicks + 1");

    check(batch(host, 303, 61, ",\"al\":[[1700,2700]]", 2) && rule(relay, 1700),
          "an alias order is active before target despawn");
    SwVehicleRemoved removed{}; removed.size = sizeof removed; removed.scope = SWPLUGIN_REMOVE_WORLD; removed.vehicle_id = 2700;
    host.dispatch_removed(removed); tick(host, 304);
    check(!rule(relay, 1700), "world target removal deletes dependent fake order and appearance rule");
    check(number(status_data(host, "webmap"), "fakeOrdersDespawn") == 1,
          "fakeOrdersDespawn counts removed orders rather than despawn events");

    SwWorldReset reset{}; reset.size = sizeof reset; reset.generation = 2;
    host.dispatch_reset(reset); tick(host, 0, 2);
    check(relay.appearances.rules.empty(), "world generation reset clears both plugin order and appearance state");
    host.shutdown_all();
    if (failures) { std::printf("RESULT: FAIL (%d checks)\n", failures); return 1; }
    std::puts("RESULT: ok"); return 0;
}
