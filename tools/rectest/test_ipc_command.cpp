#include "../../src/common/ipc_command.h"
#include <cstdio>

int main() {
    int failures = 0;
    auto check = [&](bool ok, const char* name) {
        std::printf("CHECK %s %s\n", ok ? "ok" : "FAIL", name); if (!ok) ++failures;
    };
    std::string line = ipcc::make_request(ipcc::Command::configSet, ipcc::config_value_fields("a.\"b", 0.123456789));
    ipcc::Request request(line);
    check(request.parse_name() && request.command == ipcc::Command::configSet, "command round trip");
    ipcc::ConfigSet set = ipcc::ConfigSet::parse(request);
    check(set.valid && set.key == "a.\"b" && set.value == 0.123456789, "config value round trip");
    for (const char* invalid : {
        "{\"cmd\":\"config.set\",\"plugin\":\"a\",\"defaults\":false}",
        "{\"cmd\":\"config.set\",\"plugin\":\"a\",\"defaults\":true,\"key\":\"a.x\"}",
        "{\"cmd\":\"config.set\",\"key\":\"a.x\"}"
    }) {
        std::string input = invalid; ipcc::Request r(input);
        check(!ipcc::ConfigSet::parse(r).valid, "invalid config form rejected");
    }
    std::string debug = "{\"cmd\":\"debug.t18\",\"peer\":18446744073709551615}";
    ipcc::Request d(debug); uint64_t peer = 0;
    check(d.parse_name() && d.id64("peer", peer) && peer == UINT64_MAX, "64-bit peer");
    std::vector<json::ObjectField> fields;
    std::string plugin = "{\"cmd\":\"fixture.ping\"}";
    check(json::scan_object(plugin, fields), "strict request");
    std::string scoped = ipcc::with_scope(plugin, fields, {"id\"", "instance", "fixture", "1.2.3"});
    check(json::scan_object(scoped, fields) && fields.size() == 5, "scoped request escapes values");
    check(ipcc::with_scope(scoped, fields, {"x", "i", "p", "v"}).empty(), "reserved scope rejected");
    check(!json::scan_object("{\"cmd\":\"a\",\"cmd\":\"b\"}", fields), "duplicate command rejected");
    check(ipcc::command_for("config.root") == ipcc::Command::configRoot &&
          ipcc::command_for("fixture.ping") == ipcc::Command::plugin, "built-in and extension names");
    ipcc::Scope scope{ "id", "instance", "fixture", "1.2.3", true };
    std::string reply;
    check(ipcc::correlate_reply("{}", scope, reply) &&
          ipcc::matches_scope_reply(reply, scope.id, scope.instance), "empty reply receives correlation fields");
    for (const char* invalid : { "{\"id\":1}", "{\"id\":null}", "{\"instance\":1}", "{\"instance\":null}" })
        check(!ipcc::correlate_reply(invalid, scope, reply), "non-string correlation rejected");
    check(ipcc::correlate_reply("{\"\\u0069d\":\"id\",\"instance\":\"instance\"}", scope, reply) &&
          ipcc::matches_scope_reply(reply, "id", "instance"), "escaped correlation field name");
    check(ipcc::read_scope("{\"id\":\"id\",\"expected\\u0049nstance\":\"instance\","
                           "\"expectedPlugin\":\"設定\",\"expectedPluginVersion\":\"1.2.3\"}", scope, fields) &&
          scope.enabled && scope.plugin == "設定", "escaped scope names and Unicode values");
    for (const char* invalid : {
        "{\"id\":1,\"expectedInstance\":\"i\",\"expectedPlugin\":\"p\",\"expectedPluginVersion\":\"v\"}",
        "{\"id\":\"i\",\"expectedInstance\":null,\"expectedPlugin\":\"p\",\"expectedPluginVersion\":\"v\"}",
        "{\"id\":\"i\",\"expectedInstance\":\"i\\u0000x\",\"expectedPlugin\":\"p\",\"expectedPluginVersion\":\"v\"}"
    }) {
        ipcc::Scope parsed;
        check(!ipcc::read_scope(invalid, parsed, fields), "invalid scope rejected");
    }
    std::printf("RESULT: %s\n", failures ? "FAIL" : "ok"); return failures ? 1 : 0;
}
