#include "../../plugins/webmap/webmap_gui_logic.h"
#include <iostream>

namespace {
int checks = 0, failures = 0;
void check(bool okay, const char* name) {
    ++checks;
    std::cout << (okay ? "PASS: " : "FAIL: ") << name << "\n";
    if (!okay) ++failures;
}
const char* data_template =
    "\"batches\":1,\"samples\":10,\"receiveAgeMs\":%u,\"sentEntries\":10,\"lastSentAgeMs\":%u,"
    "\"vehMatched\":%u,\"vehBadRecent\":%u,\"matchOk\":10,\"matchBad\":0,\"matchBand\":0,"
    "\"kindVehicles\":4,\"offsetKnown\":%s,\"offset\":1,\"trusted\":%s,\"kindsKnown\":true,"
    "\"arrivalSamples\":41,\"votes\":64";
std::string data(unsigned receiveAge = 0, unsigned sentAge = 0, unsigned matched = 5,
                 unsigned bad = 0, bool offsetKnown = true, bool trusted = true) {
    char text[1024]; snprintf(text, sizeof text, data_template, receiveAge, sentAge, matched, bad,
        offsetKnown ? "true" : "false", trusted ? "true" : "false");
    return text;
}
std::string status(const std::string& d) { return "{\"data\":{" + d + "}}"; }
std::string config(bool enabled = true) {
    return std::string("{\"config\":{\"webmap.addonMissile\":") + (enabled ? "1" : "0") +
        ",\"webmap.addonShip\":0,\"webmap.addonTank\":0,\"webmap.addonSub\":0,"
        "\"webmap.addonAir\":0,\"webmap.addonOther\":0},\"fields\":[]}";
}
bool has_choice(const webmap_gui::Stage& stage, const char* wanted) {
    for (unsigned i = 0; i < stage.choiceCount; ++i) if (std::string(stage.choices[i]) == wanted) return true;
    return false;
}
void test_states() {
    auto m = webmap_gui::evaluate(status("\"batches\":0,\"samples\":0,\"sentEntries\":0,\"vehMatched\":0,\"vehBadRecent\":0,\"matchOk\":0,\"matchBad\":0,\"matchBand\":0,\"kindVehicles\":0,\"offsetKnown\":false,\"trusted\":false,\"kindsKnown\":false"), config(), 3);
    check(m.stages[0].current == "未受信" && m.stages[0].tip.find("@sk7z") != std::string::npos, "未受信札と連絡先の文");
    check(webmap_gui::badge_tooltip(m, 0, 0) == m.stages[0].tip, "未受信札の文を画面部品から分離");
    check(m.overall == "受信待ち" && m.overallTone == webmap_gui::tone_gray, "未受信の全体札は受信待ち(同期中ではない)");
    check(!*m.stages[1].current && m.stages[1].tone == webmap_gui::tone_gray &&
        !*m.stages[2].current, "未受信では時刻の同期・位置の検証の札をどれも点けない");
    m = webmap_gui::evaluate(status(data(3000, 100, 0, 0, false, false)), config(), 3);
    check(m.overall == "受信待ち" && !*m.stages[1].current, "途絶して時刻が未確定なら受信待ち・測定中にしない");
    m = webmap_gui::evaluate(status(data(3000, 100)), config(), 3);
    check(m.overall == "受信待ち" && m.stages[1].current == "完了", "途絶しても分かった時刻のずれは残す");
    m = webmap_gui::evaluate(status(data(0, 100, 0, 0, false, false)), config(), 3);
    check(m.overall == "時刻を同期中" && m.overallTone == webmap_gui::tone_yellow, "受信中で時刻が未確定なら時刻を同期中");
    m = webmap_gui::evaluate(status(data(2999, 100)), config(), 3);
    check(m.stages[0].current == "受信中", "受信 2,999 ms は受信中");
    m = webmap_gui::evaluate(status(data(3000, 100)), config(), 3);
    check(m.stages[0].current == "途絶" && m.stages[0].tone == webmap_gui::tone_red, "受信 3,000 ms は途絶");
    m = webmap_gui::evaluate(status(data(0, 100, 0, 0, false, false)), config(), 3);
    check(m.stages[1].current == "測定中" && m.stages[1].numbers == "測定中（到着観測 41 回・位置照合 64 回）", "未同期の状態と実測値");
    m = webmap_gui::evaluate(status(data(0, 100, 3, 1, true, true)), config(), 3);
    check(m.stages[2].current == "不一致" && m.stages[2].tip.find("その車両には WebMap の位置を使いません") != std::string::npos,
        "部分不一致は個別車両だけの案内");
    m = webmap_gui::evaluate(status(data(0, 100, 5, 0, true, true)), config(), 3);
    check(webmap_gui::badge_tooltip(m, 2, 2) == "位置が一致しない車両があります。その車両には WebMap の位置を使いません。",
        "非選択の不一致札も個別拒否の文");
    m = webmap_gui::evaluate(status(data(0, 100, 3, 3, true, false)), config(), 3);
    check(m.overall == "停止中（位置が一致しない）" && m.overallTone == webmap_gui::tone_red &&
        m.stages[2].tip.find("@sk7z") != std::string::npos, "全体拒否札と連絡先の文");
    check(webmap_gui::badge_tooltip(m, 2, 2) == m.stages[2].tip, "全体拒否の札にモックの説明");
    m = webmap_gui::evaluate(status(data(0, 100)), config(false), 3);
    check(m.overall == "未使用" && m.overallTone == webmap_gui::tone_gray, "全種類 OFF は未使用");
}
void test_dispatch() {
    auto m = webmap_gui::evaluate(status(data(0, 1999)), config(), 3);
    check(m.stages[3].current == "配信中" && m.stages[3].tone == webmap_gui::tone_green &&
        m.stages[3].tip == "遠くの車両の位置を WebMap の位置で補って配信しています。", "送信 1,999 ms は配信中・モックのツールチップ");
    m = webmap_gui::evaluate(status(data(0, 2000)), config(), 3);
    check(m.stages[3].current == "停止" && m.stages[3].tone == webmap_gui::tone_gray, "送信 2,000 ms は停止");
    m = webmap_gui::evaluate(status(data(0, 1)), config(), 1);
    check(m.stages[3].current == "停止", "relay 無効では停止");
    m = webmap_gui::evaluate(status(data(0, 1, 2, 0, true, true)), config(), 3);
    check(m.stages[3].numbers == "10 件", "実際の送信累計を表示");
}
void test_offset_text() {
    auto with_offset = [](const char* k) {
        std::string d = data(); d.replace(d.find("\"offset\":1"), 10, std::string("\"offset\":") + k);
        return webmap_gui::evaluate(status(d), config(), 3).stages[1].numbers;
    };
    check(with_offset("-1") == "ずれ −1 tick（約 0.02 秒、WebMap が進み・補正済み）", "ずれは tick と符号と向き(WebMap が進み)");
    check(with_offset("3") == "ずれ +3 tick（約 0.05 秒、WebMap が遅れ・補正済み）", "ずれは tick と符号と向き(WebMap が遅れ)");
    check(with_offset("0") == "ずれ 0 tick（一致）", "ずれ 0 は一致");
}
void test_missing() {
    std::string missingReceive = data(0, 10); size_t pos = missingReceive.find("\"receiveAgeMs\":0,");
    missingReceive.erase(pos, strlen("\"receiveAgeMs\":0,"));
    auto m = webmap_gui::evaluate(status(missingReceive), config(), 3);
    check(m.stages[0].current == "取得不全" && m.overall == "状態を取得できません", "receiveAgeMs 欠損を未受信扱いしない");
    check(webmap_gui::badge_tooltip(m, 0, 3) == "状態の一部を取得できません。再取得しています。", "取得不全札の説明");
    std::string missingSent = data(0, 10); pos = missingSent.find("\"lastSentAgeMs\":10,");
    missingSent.erase(pos, strlen("\"lastSentAgeMs\":10,"));
    m = webmap_gui::evaluate(status(missingSent), config(), 3);
    check(m.stages[3].current == "取得不全", "送信実績ありの lastSentAgeMs 欠損は取得不全");
    m = webmap_gui::evaluate("{\"data\":{}}", config(), 3);
    check(m.stages[0].current == "取得不全" && m.stages[1].current == "取得不全", "診断値不足をゼロ表示しない");
    check(has_choice(m.stages[0], "取得不全") && has_choice(m.stages[1], "取得不全") &&
        has_choice(m.stages[2], "取得不全") && has_choice(m.stages[3], "取得不全"),
        "全状態札に取得不全の表示候補がある");
}
void test_mutations() {
    check(webmap_gui::set_request(0, true) == "{\"cmd\":\"config.set\",\"key\":\"webmap.addonMissile\",\"value\":1}",
        "チェック変更は対象キーを一度だけ送る");
    check(webmap_gui::set_request(5, false) == "{\"cmd\":\"config.set\",\"key\":\"webmap.addonOther\",\"value\":0}",
        "その他の種類も対象キーだけ送る");
    check(webmap_gui::defaults_request() == "{\"cmd\":\"config.set\",\"plugin\":\"webmap\",\"defaults\":true}",
        "既定に戻す要求は一件");
    auto f = webmap_gui::mutation_feedback("{\"ok\":true,\"config\":{}}", false);
    check(f.success && f.tone == webmap_gui::tone_green && f.label == "変更しました", "保存成功札");
    f = webmap_gui::mutation_feedback("{\"ok\":false,\"error\":\"config_write_failed\"}", false);
    check(!f.success && f.tone == webmap_gui::tone_red && f.message == "設定ファイルに保存できませんでした。", "保存失敗札");
    f = webmap_gui::mutation_feedback("", true);
    check(f.unknown && f.tone == webmap_gui::tone_yellow && f.label == "変更結果不明", "通信異常の結果不明札");
}
}

int main() {
    test_states(); test_dispatch(); test_offset_text(); test_missing(); test_mutations();
    if (failures) std::cout << "RESULT: FAIL (" << failures << "/" << checks << ")\n";
    else std::cout << "RESULT: ok (" << checks << " checks)\n";
    return failures ? 1 : 0;
}
