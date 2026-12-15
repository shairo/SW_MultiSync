#pragma once
#include "fakemissile_version.h"

namespace fakemissile {
enum Setting { enabled, trail, depth, underShip, stale, settingCount };
struct SettingDef {
    const char* key;
    uint32_t type;
    double initial, min, max;
    const char* label;
    const char* help;
};
inline constexpr SettingDef settings[] = {
    {"enabled", SWPLUGIN_CFG_BOOL, 1, 0, 1, "噴煙補正を使う", "アドオンの命令に従って、ミサイルの噴煙の位置を補正します。"},
    {"trailM", SWPLUGIN_CFG_F64, 5, 0, 1000, "後ろへ引く距離", "追従先の進行方向と逆へ引く距離です。単位はメートルです。"},
    {"parkDepthM", SWPLUGIN_CFG_F64, 300, 0, 10000, "ミサイルの待機の深さ", "船の下・待機位置のどちらも、この深さだけ真下へ離します。"},
    {"parkUnderShip", SWPLUGIN_CFG_BOOL, 1, 0, 1, "船下にミサイルを待機させる", "無効にすると、待機位置での待機の命令があればそちらを使います。"},
    {"staleTicks", SWPLUGIN_CFG_I32, 300, 1, 3600, "命令の有効期間", "最後の命令を受信してから使える期間です。単位は世界 tick です。"}
};
}
