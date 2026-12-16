#pragma once

#include <cstdio>
#include <cerrno>
#include <limits>
#include <cmath>
#include <string>
#include "../../src/common/json.h"

namespace webmap_gui {

enum Tone { tone_gray, tone_green, tone_yellow, tone_red };
// Screen order (the grid and the Tab order): ミサイル | 無人機 / 船 | 戦車 / 潜水艦 | 航空機 / そのほか.
constexpr unsigned kGuiKindCount = 7;
static const char* const kKindKeys[kGuiKindCount] = {
    "addonMissile", "addonDrone", "addonShip", "addonTank", "addonSub", "addonAir", "addonOther"
};
static const char* const kKindLabels[kGuiKindCount] = { "ミサイル", "無人機", "船", "戦車", "潜水艦", "航空機", "そのほか" };
// 非推奨の札は、MultiSync が乗っている人の位置を配信できる種類に付ける。ミサイルと無人機には付けない(WebMap だけが位置を補える)。
static const bool kKindDeprecated[kGuiKindCount] = { false, false, true, true, true, true, true };
static const char* const kDroneTooltip = "座席があり、誰も乗っていない航空機に WebMap の位置を使います。";
static const char* const kContact = "解決しない場合や、ゲームのアップデート後に動かなくなった場合は、連携プラグインの作者 @sk7z までご連絡ください。";

struct Stage {
    const char* name = "";
    const char* current = "";
    const char* choices[4] = {};
    unsigned choiceCount = 0;
    Tone tone = tone_gray;
    std::string numbers;
    std::string tip;
};
struct Model {
    bool valid = false;
    bool configValid = false;
    bool kinds[kGuiKindCount] = {};
    bool connected = false;
    bool relay = false;
    bool trustedKnown = false;
    bool trusted = false;
    std::string overall = "受信待ち";
    Tone overallTone = tone_gray;
    std::string overallTip = "WebMap から位置が届くのを待っています。";
    Stage stages[4];
    std::string matchOk, matchBad, kindVehicles;
    bool kindsKnown = false;
    bool droneKnown = false;          // the latest list carried a Drone array (kindDroneVehicles present)
    std::string droneVehicles;
};

inline std::string count_text(uint64_t n) {
    std::string s = std::to_string(n);
    for (int i = (int)s.size() - 3; i > 0; i -= 3) s.insert((size_t)i, ",");
    return s;
}

inline bool value_u64(const char* object, const char* key, uint64_t& out) {
    const char* raw = json::find_value(object, key);
    if (!raw || *raw == '-' || *raw == '"') return false;
    errno = 0; char* end = nullptr; unsigned long long n = strtoull(raw, &end, 10);
    if (end == raw || errno == ERANGE || (*end != ',' && *end != '}' && *end != ']' && *end != ' ' && *end != '\r' && *end != '\n' && *end != '\t')) return false;
    out = (uint64_t)n; return true;
}

inline Stage stage(const char* name, const char* current, Tone tone, const char* tip,
                   const char* a, const char* b = nullptr, const char* c = nullptr, const char* d = nullptr) {
    Stage s; s.name = name; s.current = current; s.tone = tone; s.tip = tip;
    if (a) s.choices[s.choiceCount++] = a; if (b) s.choices[s.choiceCount++] = b; if (c) s.choices[s.choiceCount++] = c; if (d) s.choices[s.choiceCount++] = d;
    return s;
}

inline Model evaluate(const std::string& statusJson, const std::string& configJson, uint32_t snapshotFlags) {
    Model m;
    m.connected = true;
    m.relay = (snapshotFlags & 0x02u) != 0;
    const char* cfg = json::find_value(configJson.c_str(), "config");
    m.configValid = cfg != nullptr;
    bool anyEnabled = false;
    for (unsigned i = 0; i < kGuiKindCount; ++i) {
        if (!cfg || !json::get_bool(cfg, (std::string("webmap.") + kKindKeys[i]).c_str(), m.kinds[i])) m.configValid = false;
        anyEnabled = anyEnabled || m.kinds[i];
    }
    const char* data = json::find_value(statusJson.c_str(), "data");
    uint64_t batches = 0, samples = 0, receiveAge = 0, sentEntries = 0, lastSentAge = 0;
    uint64_t matched = 0, badRecent = 0, matchOk = 0, matchBad = 0, matchBand = 0, kindVehicles = 0, kindDroneVehicles = 0;
    bool offsetKnown = false, trusted = false;
    int64_t offset = 0; double offsetValue = 0;
    bool haveBatches = data && value_u64(data, "batches", batches);
    bool haveSamples = data && value_u64(data, "samples", samples);
    bool haveReceiveAge = data && value_u64(data, "receiveAgeMs", receiveAge);
    bool haveSentEntries = data && value_u64(data, "sentEntries", sentEntries);
    bool haveLastSentAge = data && value_u64(data, "lastSentAgeMs", lastSentAge);
    bool haveMatched = data && value_u64(data, "vehMatched", matched);
    bool haveBadRecent = data && value_u64(data, "vehBadRecent", badRecent);
    bool haveMatchOk = data && value_u64(data, "matchOk", matchOk);
    bool haveMatchBad = data && value_u64(data, "matchBad", matchBad);
    bool haveMatchBand = data && value_u64(data, "matchBand", matchBand);
    bool haveKindVehicles = data && value_u64(data, "kindVehicles", kindVehicles);
    // Optional: absent before a list with a Drone array (an older Bridge / MapViewer). Not part of `core`.
    const bool haveKindDrone = data && value_u64(data, "kindDroneVehicles", kindDroneVehicles);
    bool haveOffsetKnown = data && json::get_bool(data, "offsetKnown", offsetKnown);
    bool haveTrusted = data && json::get_bool(data, "trusted", trusted);
    bool haveOffset = data && json::get_num(data, "offset", offsetValue);
    bool kindsKnown = false, haveKindsKnown = data && json::get_bool(data, "kindsKnown", kindsKnown);
    m.trustedKnown = haveTrusted; m.trusted = trusted;
    if (haveOffset && std::isfinite(offsetValue) && offsetValue >= (double)(std::numeric_limits<int64_t>::min)() &&
        offsetValue < (double)(std::numeric_limits<int64_t>::max)()) offset = (int64_t)offsetValue;
    else if (haveOffset) haveOffset = false;
    m.kindsKnown = haveKindsKnown && kindsKnown;

    const bool core = data && haveBatches && haveSamples && haveSentEntries && haveMatched && haveBadRecent &&
        haveMatchOk && haveMatchBad && haveMatchBand && haveKindVehicles && haveOffsetKnown && haveTrusted && haveKindsKnown;
    m.valid = m.configValid && core && (!offsetKnown || haveOffset) && (batches == 0 || haveReceiveAge);
    const bool receiveComplete = haveBatches && haveSamples && (batches == 0 || haveReceiveAge);
    const bool receiving = receiveComplete && batches > 0 && receiveAge < 3000;
    const bool stale = receiveComplete && batches > 0 && receiveAge >= 3000;

    Stage rx = stage("WebMap からの受信", "取得不全", tone_gray,
        "状態の一部を取得できません。再取得しています。", "未受信", "受信中", "途絶", "取得不全");
    if (receiveComplete && batches == 0) {
        rx.current = "未受信"; rx.tone = tone_gray;
        rx.tip = std::string("WebMapBridge から位置がまだ届いていません。WebMapBridge が起動して接続済みか、ゲームに WebMap のアドオンが入っているかを確認してください。") + kContact;
        rx.numbers = count_text(batches) + " 束・" + count_text(samples) + " 件";
    } else if (receiving || stale) {
        rx.current = stale ? "途絶" : "受信中"; rx.tone = stale ? tone_red : tone_green;
        rx.tip = stale ? std::string("位置が届かなくなりました。WebMapBridge が止まったか、接続が切れた可能性があります。届かない間は、ゲーム本来の位置だけで同期します。") + kContact
                       : "WebMapBridge から車両の位置が届いています。";
        rx.numbers = count_text(batches) + " 束・" + count_text(samples) + " 件";
    }
    m.stages[0] = rx;

    Stage sync = stage("時刻の同期", "取得不全", tone_gray,
        "状態の一部を取得できません。再取得しています。", "測定中", "完了", "取得不全");
    if (haveOffsetKnown) {
        if (!offsetKnown && receiveComplete && !receiving) {
            // Nothing arrives, so nothing is being measured: no badge is lit.
            sync.current = ""; sync.tone = tone_gray;
            sync.tip = "WebMap から位置が届くと、時刻のずれを測り始めます。";
            sync.numbers = "位置が届くのを待っています";
        } else if (!offsetKnown) {
            sync.current = "測定中"; sync.tone = tone_yellow;
            sync.tip = "届いた位置から、サーバーとの時刻のずれを測っています。通常は数十秒で終わります。終わるまでは WebMap の位置を使いません。";
            uint64_t arrivals = 0, votes = 0;
            bool haveArrivals = data && value_u64(data, "arrivalSamples", arrivals);
            bool haveVotes = data && value_u64(data, "votes", votes);
            if (haveArrivals && haveVotes) sync.numbers = "測定中（到着観測 " + count_text(arrivals) + " 回・位置照合 " + count_text(votes) + " 回）";
        } else if (haveOffset) {
            sync.current = "完了"; sync.tone = tone_green; sync.tip = "時刻のずれが分かり、補正しています。";
            // offset K = server tick - WebMap tick: negative means WebMap's tick count is ahead.
            const unsigned long long ticks = offset < 0 ? 0ULL - (unsigned long long)offset : (unsigned long long)offset;
            char b[160];
            if (offset == 0) std::snprintf(b, sizeof b, "ずれ 0 tick（一致）");
            else std::snprintf(b, sizeof b, "ずれ %s%llu tick（約 %.2f 秒、WebMap が%s・補正済み）",
                offset < 0 ? "−" : "+", ticks, (double)ticks / 60.0, offset < 0 ? "進み" : "遅れ");
            sync.numbers = b;
        }
    }
    m.stages[1] = sync;

    Stage verify = stage("位置の検証", "取得不全", tone_gray,
        "状態の一部を取得できません。再取得しています。", "確認中", "正常", "不一致", "取得不全");
    if (haveOffsetKnown && haveTrusted && haveMatched && haveBadRecent) {
        verify.numbers = "一致 " + count_text(matched) + " 台・不一致 " + count_text(badRecent) + " 台";
        if (!offsetKnown && receiveComplete && !receiving) {
            verify.current = ""; verify.tone = tone_gray;
            verify.tip = "WebMap から位置が届き、時刻のずれが分かってから確認します。";
        } else if (!offsetKnown || matched == 0) {
            verify.current = "確認中"; verify.tone = tone_yellow;
            verify.tip = "ゲーム内の位置と照らし合わせています。照らし合わせられる車両が近くにない間は、この状態が続きます。";
        } else if (badRecent > 0) {
            verify.current = "不一致"; verify.tone = tone_red;
            verify.tip = trusted ? "位置が一致しない車両があります。その車両には WebMap の位置を使いません。"
                : std::string("複数の車両で位置が一致しないため、WebMap の位置を使うのを止めています。ゲームや WebMap のアドオンの更新で、位置の形式が変わった可能性があります。") + kContact;
        } else {
            verify.current = "正常"; verify.tone = tone_green; verify.tip = "WebMap の位置とゲーム内の位置が一致しています。";
        }
    }
    m.stages[2] = verify;

    Stage dispatch = stage("プレイヤーへの配信", "取得不全", tone_gray,
        "状態の一部を取得できません。再取得しています。", "停止", "配信中", "取得不全");
    if (haveSentEntries) dispatch.numbers = count_text(sentEntries) + " 件";
    const bool dispatchPrerequisites = m.configValid && anyEnabled && (snapshotFlags & 0x01u) && m.relay && receiving && haveTrusted && trusted;
    if (haveSentEntries && sentEntries > 0 && !haveLastSentAge) {
        dispatch.current = "取得不全"; dispatch.tone = tone_gray;
        dispatch.tip = "状態の一部を取得できません。再取得しています。";
    } else if (haveSentEntries && (!dispatchPrerequisites || sentEntries == 0)) {
        dispatch.current = "停止"; dispatch.tone = tone_gray;
        dispatch.tip = "WebMap の位置は配信していません。種類がどれもチェックされていないか、上の項目のどれかが終わっていません。";
    } else if (haveSentEntries && dispatchPrerequisites && haveLastSentAge) {
        bool active = lastSentAge < 2000;
        dispatch.current = active ? "配信中" : "停止"; dispatch.tone = active ? tone_green : tone_gray;
        dispatch.tip = active ? "遠くの車両の位置を WebMap の位置で補って配信しています。"
            : "WebMap の位置は配信していません。種類がどれもチェックされていないか、上の項目のどれかが終わっていません。";
    }
    // Sync improvement (relay) stopped: nothing is sent whatever the other stages say, so the reason says that.
    if ((snapshotFlags & 0x01u) && !m.relay && dispatch.current == "停止")
        dispatch.tip = "同期改善が停止しているため、配信していません。";
    m.stages[3] = dispatch;

    if (m.configValid && !anyEnabled) {
        m.overall = "未使用"; m.overallTone = tone_gray; m.overallTip = "車両の種類がどれもチェックされていません。";
    } else if (haveOffsetKnown && offsetKnown && haveTrusted && !trusted) {
        m.overall = "停止中（位置が一致しない）"; m.overallTone = tone_red;
        m.overallTip = std::string("複数の車両で位置が一致しないため、WebMap の位置を使うのを止めています。ゲームや WebMap のアドオンの更新で、位置の形式が変わった可能性があります。") + kContact;
    } else if (!m.valid) {
        m.overall = "状態を取得できません"; m.overallTone = tone_gray;
        m.overallTip = "状態の一部を取得できません。再取得しています。";
    } else if (receiveComplete && (batches == 0 || stale)) {
        m.overall = "受信待ち"; m.overallTone = tone_gray;
        m.overallTip = batches == 0
            ? "WebMap から位置がまだ届いていません。WebMapBridge が起動して接続済みかを確認してください。届くまでは、ゲーム本来の位置だけで同期します。"
            : "WebMap から位置が届かなくなりました。届くまでは、ゲーム本来の位置だけで同期します。";
    } else if (!receiveComplete || !haveOffsetKnown || !offsetKnown) {
        m.overall = "時刻を同期中"; m.overallTone = tone_yellow;
        m.overallTip = "WebMap からの位置を待っているか、時刻のずれを測っています。";
    } else if (!m.relay) {
        // Receiving and the clock work without the relay, but nothing reaches the players until it starts.
        m.overall = "待機中（同期改善が停止中）"; m.overallTone = tone_gray;
        m.overallTip = "同期改善を開始すると、WebMap の位置を使って配信します。位置の受信と時刻の同期は続けています。";
    } else {
        m.overall = "連携中"; m.overallTone = tone_green; m.overallTip = "WebMap の位置を使える状態です。";
    }
    if (!(snapshotFlags & 0x01u)) {   // server not running (SWPLUGIN_GUI_SNAPSHOT_HOOKED clear): settings only
        m.overall = "サーバー未起動"; m.overallTone = tone_gray;
        m.overallTip = "サーバーが起動していないため、WebMap の位置は届きません。設定は保存され、次回の起動時に使われます。";
    }
    if (haveMatchOk && haveMatchBad && haveMatchBand) m.matchOk = count_text(matchOk + matchBad + matchBand);
    if (haveMatchBad) m.matchBad = count_text(matchBad);
    if (haveKindVehicles) m.kindVehicles = count_text(kindVehicles);
    m.droneKnown = haveKindDrone;
    if (haveKindDrone) m.droneVehicles = count_text(kindDroneVehicles);
    return m;
}

inline std::string badge_tooltip(const Model& model, unsigned stageIndex, unsigned choiceIndex) {
    const std::string incomplete = "状態の一部を取得できません。再取得しています。";
    if (stageIndex >= 4) return incomplete;
    const Stage& s = model.stages[stageIndex];
    if (choiceIndex >= s.choiceCount || !s.choices[choiceIndex]) return incomplete;
    const std::string label = s.choices[choiceIndex];
    if (label == s.current) return s.tip;
    if (label == "取得不全") return incomplete;
    if (stageIndex == 0) {
        if (choiceIndex == 0) return std::string("WebMapBridge から位置がまだ届いていません。WebMapBridge が起動して接続済みか、ゲームに WebMap のアドオンが入っているかを確認してください。") + kContact;
        if (choiceIndex == 1) return "WebMapBridge から車両の位置が届いています。";
        return std::string("位置が届かなくなりました。WebMapBridge が止まったか、接続が切れた可能性があります。届かない間は、ゲーム本来の位置だけで同期します。") + kContact;
    }
    if (stageIndex == 1) return choiceIndex == 0
        ? "届いた位置から、サーバーとの時刻のずれを測っています。通常は数十秒で終わります。終わるまでは WebMap の位置を使いません。"
        : "時刻のずれが分かり、補正しています。";
    if (stageIndex == 2) {
        if (choiceIndex == 0) return "ゲーム内の位置と照らし合わせています。照らし合わせられる車両が近くにない間は、この状態が続きます。";
        if (choiceIndex == 1) return "WebMap の位置とゲーム内の位置が一致しています。";
        if (!model.trustedKnown) return incomplete;
        return model.trusted ? "位置が一致しない車両があります。その車両には WebMap の位置を使いません。"
            : std::string("複数の車両で位置が一致しないため、WebMap の位置を使うのを止めています。ゲームや WebMap のアドオンの更新で、位置の形式が変わった可能性があります。") + kContact;
    }
    return choiceIndex == 0
        ? "WebMap の位置は配信していません。種類がどれもチェックされていないか、上の項目のどれかが終わっていません。"
        : "遠くの車両の位置を WebMap の位置で補って配信しています。";
}

inline std::string set_request(unsigned index, bool value) {
    if (index >= kGuiKindCount) return {};
    return std::string("{\"cmd\":\"config.set\",\"key\":\"webmap.") + kKindKeys[index] + "\",\"value\":" + (value ? "1}" : "0}");
}
inline std::string defaults_request() { return "{\"cmd\":\"config.set\",\"plugin\":\"webmap\",\"defaults\":true}"; }

// The notice under the kind checkboxes: with the server running the change is live at once; without it the change is
// only saved and takes effect when the server starts.
inline const char* save_notice(bool hooked) {
    return hooked ? "変更はすぐに効き、自動で保存されます。" : "変更は自動で保存されます。サーバーの起動時に反映されます。";
}

struct MutationFeedback { bool success = false; bool unknown = false; bool pending = false; std::string label, message; Tone tone = tone_gray; };
inline MutationFeedback mutation_feedback(const std::string& reply, bool transportFailed) {
    MutationFeedback result;
    if (transportFailed) {
        result.unknown = true; result.label = "変更結果不明"; result.tone = tone_yellow;
        result.message = "変更結果が分からないため、設定を再取得しています。"; return result;
    }
    bool ok = false;
    if (json::get_bool(reply.c_str(), "ok", ok) && ok) {
        // reloaded:false: saved, the server has not re-read it (applied at the next connection). No "reloaded" at all:
        // saved without a server (applied when the server starts). Otherwise the server has applied it.
        const bool hasReloaded = json::find_value(reply.c_str(), "reloaded") != nullptr;
        bool reloaded = false, saved = false;
        json::get_bool(reply.c_str(), "reloaded", reloaded);
        json::get_bool(reply.c_str(), "saved", saved);
        if (hasReloaded && !reloaded) {
            result.success = true; result.pending = true; result.label = "保存しました"; result.tone = tone_yellow;
            result.message = "保存しました。サーバーへの反映は次の接続のときに行います。"; return result;
        }
        if (saved && !hasReloaded) {
            result.success = true; result.label = "保存しました"; result.tone = tone_green;
            result.message = "保存しました。サーバーの起動時に反映されます。"; return result;
        }
        result.success = true; result.label = "変更しました"; result.tone = tone_green;
        result.message = "変更しました。"; return result;   // the notice above already says it takes effect and is saved
    }
    std::string error; json::get_str(reply.c_str(), "error", error);
    result.label = "変更できません"; result.tone = tone_red;
    result.message = error == "config_write_failed" ? "設定ファイルに保存できませんでした。" : "設定を変更できませんでした。";
    return result;
}

} // namespace webmap_gui
