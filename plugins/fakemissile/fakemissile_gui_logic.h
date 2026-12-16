#pragma once
#include <array>
#include <charconv>
#include <limits>
#include <string_view>
#include "fakemissile_settings.h"
#include "fakemissile_gui.h"
#include "../../src/common/json.h"

namespace fakemissile_gui {
using namespace fakemissile;

enum Tone { gray, green, yellow, red };
enum BadgeId { connecting, ready, unavailable, waiting, current, expired, stopped, empty, applying, failed };
inline constexpr struct Badge {
    const char* label;
    Tone tone;
    const char* tip;
} badges[] = {
    {"接続待ち", gray, "サーバーの世界 tick と WebMap の命令表を待っています。"},
    {"接続中", green, "WebMap の命令表を読み取れています。"},
    {"取得不全", red, "WebMap の命令表を取得できません。次の世界 tick で再取得します。"},
    {"命令待ち", gray, "このワールドで時刻の分かる命令の受信を待っています。"},
    {"受信中", green, "有効期間内の命令を受信しました。命令の一覧が空でもこの状態になります。"},
    {"期限切れ", yellow, "最後の命令は現在の世界 tick で使えないため、補正を解除します。"},
    {"停止", gray, "噴煙補正の設定が無効です。登録した補正を解除します。"},
    {"対象なし", gray, "現在登録されている補正はありません。有効な命令や対象の車両を待っています。"},
    {"補正中", green, "車両の補正ルールを登録しています。プレイヤーへの反映は車両の送信状況によります。"},
    {"失敗あり", red, "補正の登録または解除に失敗しました。表示している失敗回数はプラグインを読み込んでからの合計です。"}
};
inline constexpr char missing[] = "状態の一部を取得できません。再取得しています。";
inline constexpr char disconnected[] = "サーバーとの接続を待っています。";
inline constexpr char dash[] = "—";
inline constexpr char inProgress[] = "反映中…";
inline constexpr char pendingText[] = "未確定";
inline constexpr char confirmText[] = "確定";
inline constexpr char changed[] = "変更しました。";
inline constexpr char rejected[] = "設定を変更できませんでした。";
inline constexpr char writeFailed[] = "設定ファイルに保存できませんでした。";
inline constexpr char invalidNumber[] = "範囲内の数値を入力してください。";
inline constexpr char uncertain[] = "変更結果が分からないため、設定を再取得しています。";
inline constexpr char savedPending[] = "保存しました。サーバーへの反映は次の接続のときに行います。";
inline constexpr char savedOffline[] = "保存しました。サーバーの起動時に反映されます。";

inline std::string count_text(uint64_t n) {
    std::string result = std::to_string(n);
    for (int i = (int)result.size() - 3; i > 0; i -= 3) result.insert(i, ",");
    return result;
}
inline std::string order_text(const std::array<std::string, 3>& counts) {
    return "追従 " + counts[0] + " 件・船の下で待機 " + counts[1] + " 件・待機位置で待機 " + counts[2] + " 件";
}
using Fields = std::vector<json::ObjectField>;
inline std::string raw(const Fields& fields, const char* key) {
    const auto* value = json::object_value(fields, key);
    return value ? *value : "";
}
inline Fields object(const std::string& input) {
    Fields fields;
    if (!json::scan_object(input, fields)) fields.clear();
    return fields;
}
inline std::string string_value(const std::string& input) {
    std::string result;
    json::strict_detail::Parser parser(input.data(), input.size());
    if (!parser.string(&result) || parser.p != parser.end) return {};
    return result;
}
inline bool unsigned_value(std::string_view input, uint64_t maxValue, uint64_t& value) {
    if (input.empty()) return false;
    auto parsed = std::from_chars(input.data(), input.data() + input.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == input.data() + input.size() && value <= maxValue;
}
inline std::string product_version(const std::string& rawVersion) {
    const std::string decoded = string_value(rawVersion);
    std::string_view version = decoded;
    for (unsigned i = 0; i < 3; ++i) {
        const auto dot = version.find('.');
        uint64_t component;
        if ((dot == version.npos) != (i == 2) || !unsigned_value(version.substr(0, dot), UINT32_MAX, component))
            return dash;
        if (i < 2) version.remove_prefix(dot + 1);
    }
    return decoded;
}
inline std::string key_name(unsigned index) {
    return std::string("fakemissile.") + settings[index].key;
}
inline bool number_value(std::string_view input, unsigned index, double& result) {
    if (input.empty()) return false;
    if (input.front() == '+') {
        input.remove_prefix(1);
        if (input.empty() || input.front() == '-') return false;
    }
    const auto& def = settings[index];
    const bool real = def.type == SWPLUGIN_CFG_F64;
    const auto end = input.data() + input.size();
    if (!real) {
        int integer = 0;
        auto parsed = std::from_chars(input.data(), end, integer);
        if (parsed.ec != std::errc{} || parsed.ptr != end) return false;
        result = integer;
    } else {
        auto parsed = std::from_chars(input.data(), end, result, std::chars_format::general);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(result) ||
            (result != 0 && std::fabs(result) < (std::numeric_limits<double>::min)())) return false;
    }
    return result >= def.min && result <= def.max;
}
inline std::string input_value(std::string_view input, unsigned index) {
    const auto first = input.find_first_not_of(" \t\r\n\v\f");
    if (first == input.npos) return {};
    input = input.substr(first, input.find_last_not_of(" \t\r\n\v\f") - first + 1);
    double value;
    if (!number_value(input, index, value)) return {};
    char buffer[64];
    auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
    if (result.ec != std::errc{}) return {};
    return std::string(buffer, result.ptr);
}
using Values = std::array<std::string, settingCount>;
inline bool config_values(const Fields& fields, Values& values) {
    for (unsigned i = 0; i < values.size(); ++i) {
        values[i] = raw(fields, key_name(i).c_str());
        double unused;
        if (!number_value(values[i], i, unused)) return false;
    }
    return true;
}
inline bool config_snapshot(const std::string& input, Values& values) {
    const auto root = object(input);
    if (!config_values(object(raw(root, "config")), values)) return false;
    const auto fields = raw(root, "fields");
    std::array<unsigned, settingCount> present{};
    json::for_each_elem(fields.c_str(), [&](const char* item) {
        size_t size;
        if (*item != '{' || !json::value_span(item, fields.c_str() + fields.size() - item, size)) return;
        const auto field = object(std::string(item, size));
        if (string_value(raw(field, "plugin")) != id) return;
        const auto name = string_value(raw(field, "name"));
        const auto type = string_value(raw(field, "type"));
        for (unsigned i = 0; i < present.size(); ++i) {
            const char* expected = settings[i].type == SWPLUGIN_CFG_BOOL ? "bool" :
                settings[i].type == SWPLUGIN_CFG_I32 ? "int" : "double";
            if (name == key_name(i)) present[i] += type == expected ? 1 : 2;
        }
    });
    for (unsigned count : present) if (count != 1) return false;
    return true;
}

struct Model {
    int provider = -1, orders = -1, correction = -1, overall = connecting;
    bool offline = true, incomplete = false, providerMissing = false;
    std::string subtitle, orderCounts, age, totals;
    std::string tip(int selected, int badge) const {
        if (offline || selected < 0 || (selected == unavailable && providerMissing)) return missing;
        if (selected == badge) return badges[badge].tip;
        return std::string("現在は『") + badges[selected].label + "』です。" + badges[selected].tip;
    }
    const char* overall_tip() const {
        if (offline) return disconnected;
        if (overall == unavailable && incomplete) return missing;
        return badges[overall].tip;
    }
};
inline Model evaluate(const std::string& status, bool connected) {
    Model m;
    m.offline = !connected;
    const auto root = object(status);
    const std::string deps = raw(root, "dependencies");
    std::string webmap = dash;
    json::for_each_elem(deps.c_str(), [&](const char* item) {
        size_t size;
        if (*item != '{' || !json::value_span(item, deps.c_str() + deps.size() - item, size)) return;
        const auto dep = object(std::string(item, size));
        if (string_value(raw(dep, "id")) == "webmap" && raw(dep, "resolved") == "true")
            webmap = product_version(raw(dep, "actualVersion"));
    });
    m.subtitle = "連携プラグイン fakemissile.dll " + product_version(raw(root, "version")) +
        (webmap == dash ? "（webmap の版を取得できません）" : "（webmap " + webmap + " を使用）");
    const auto data = connected ? object(raw(root, "data")) : Fields{};
    const auto provider = string_value(raw(data, "providerState"));
    const auto orders = string_value(raw(data, "orderState"));
    if (connected) {
        m.provider = provider == "waiting" ? connecting : provider == "ready" ? ready : unavailable;
        m.providerMissing = provider != "waiting" && provider != "ready" && provider != "error";
        m.orders = orders == "waiting" ? waiting : orders == "current" ? current : orders == "expired" ? expired : -1;
    }
    std::array<uint64_t, 3> counts{};
    std::array<bool, 3> have{};
    const char* keys[] = {"followOrders", "parkOrders", "standbyOrders"};
    for (unsigned i = 0; i < have.size(); ++i) have[i] = unsigned_value(raw(data, keys[i]), 128, counts[i]);
    if (have[0] && have[1] && have[2] && counts[0] + counts[1] + counts[2] > 128) have.fill(false);
    std::array<std::string, 3> formatted;
    for (unsigned i = 0; i < have.size(); ++i) formatted[i] = have[i] ? count_text(counts[i]) : dash;
    m.orderCounts = order_text(formatted);
    uint64_t age = 0, applied = 0, errors = 0;
    const auto rawAge = raw(data, "lastOrderAgeTicks");
    const bool haveAge = unsigned_value(rawAge, INT32_MAX, age);
    const bool haveApplied = unsigned_value(raw(data, "appliedVehicles"), 128, applied);
    const bool haveErrors = unsigned_value(raw(data, "errors"), UINT64_MAX, errors);
    m.age = "最後の命令 " + (haveAge ? count_text(age) + " tick 前" :
        rawAge.empty() && m.orders == waiting && m.provider != unavailable ? std::string("未受信") : dash);
    m.totals = "補正中の車両 " + (haveApplied ? count_text(applied) : dash) +
        " 台・失敗 " + (haveErrors ? count_text(errors) : dash) + " 回";
    const auto enabledValue = raw(data, "enabled"), failedValue = raw(data, "applyFailed");
    if (failedValue == "true") m.correction = failed;
    else if (failedValue == "false" && enabledValue == "false") m.correction = stopped;
    else if (failedValue == "false" && enabledValue == "true" && haveApplied)
        m.correction = applied ? applying : empty;
    m.incomplete = m.providerMissing || m.orders < 0 || m.correction < 0 || !haveApplied || !haveErrors ||
        !have[0] || !have[1] || !have[2] || (!haveAge && (!rawAge.empty() || m.orders == current)) ||
        (enabledValue != "true" && enabledValue != "false") || (failedValue != "true" && failedValue != "false");
    if (connected) {
        m.overall = failedValue == "true" ? failed : enabledValue == "false" ? stopped :
            m.incomplete ? unavailable : m.provider != ready ? m.provider :
            m.orders != current ? m.orders : m.correction;
    }
    return m;
}
inline std::string set_request(unsigned index, const std::string& value) {
    return "{\"cmd\":\"config.set\",\"key\":\"" + key_name(index) + "\",\"value\":" + value + "}";
}
inline constexpr char defaults_request[] = "{\"cmd\":\"config.set\",\"plugin\":\"fakemissile\",\"defaults\":true}";
struct Feedback {
    const char* message;
    bool refresh = false;
    bool unknown = false;
};
inline Feedback mutation_feedback(const std::string& reply, SwResult transport, unsigned index, Values& values) {
    if (transport == SWPLUGIN_GUI_E_STALE) return {rejected, true};
    // Refused by the host before anything was sent (busy, invalid, outside user input or no connection).
    if (transport == SWPLUGIN_GUI_E_BUSY || transport == SWPLUGIN_E_INVALID || transport == SWPLUGIN_GUI_E_DISCONNECTED)
        return {rejected};
    if (transport == SWPLUGIN_OK) {
        const auto result = object(reply);
        const auto ok = raw(result, "ok");
        if (ok == "false") {
            const auto error = string_value(raw(result, "error"));
            return {error == "config_write_failed" ? writeFailed : rejected,
                error == "stale_instance" || error == "stale_plugin" || error == "stale_plugin_version" ||
                error == "unknown_key" || error == "plugin_not_found" || error == "config_changed" || error == "plugin_changed"};
        }
        if (ok == "true") {
            Values next = values;
            double unused;
            if (index == settingCount ? string_value(raw(result, "plugin")) == id &&
                    config_values(object(raw(result, "config")), next) :
                    string_value(raw(result, "key")) == key_name(index) &&
                    number_value(next[index] = raw(result, "value"), index, unused)) {
                values = std::move(next);
                // reloaded:false: saved, not yet re-read by the server. No "reloaded" but "saved": saved without a server.
                const auto reloaded = raw(result, "reloaded");
                if (reloaded == "false") return {savedPending, true};
                if (reloaded.empty() && raw(result, "saved") == "true") return {savedOffline, true};
                return {changed, true};
            }
        }
    }
    return {uncertain, true, true};
}
}
