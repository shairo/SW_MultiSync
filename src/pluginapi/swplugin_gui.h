#ifndef SWPLUGIN_GUI_H_INCLUDED
#define SWPLUGIN_GUI_H_INCLUDED

#include "swplugin.h"
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(SWPLUGIN_GUI_BUILD_DLL)
#define SWPLUGIN_GUI_EXPORT __declspec(dllexport)
#else
#define SWPLUGIN_GUI_EXPORT
#endif

#define SWPLUGIN_GUI_ABI_MAJOR 1u
#define SWPLUGIN_GUI_ABI_MINOR 0u
#define SWPLUGIN_GUI_MAX_REPLY_BYTES 65536u

#define SWPLUGIN_GUI_E_DISCONNECTED ((SwResult)-100)
#define SWPLUGIN_GUI_E_TRANSPORT    ((SwResult)-101)
#define SWPLUGIN_GUI_E_BUSY         ((SwResult)-102)
#define SWPLUGIN_GUI_E_STALE        ((SwResult)-103)

#define SWPLUGIN_GUI_SNAPSHOT_HOOKED 0x01u
#define SWPLUGIN_GUI_SNAPSHOT_RELAY  0x02u

/*
 * サーバー ABI と独立した Windows x64 の C ABI。共用する SwText、SwVersion、
 * SwResult の 1.x レイアウトは固定。サイズと UTF-8 の規則は swplugin.h と同じ。
 * エントリ、コールバック、プラグイン HWND、ホスト呼出は GUI の UI スレッド専用。
 * スレッド生成、ネストしたメッセージループ、例外の境界越えは禁止。
 */
#pragma pack(push, 8)

typedef struct SwPluginGuiLayout {
    uint32_t size;
    uint32_t dpi;               /* 96 が 100%。端数はデバイスピクセルに丸める */
    int32_t width_px;           /* 親のクライアント領域 */
    int32_t height_px;
    HFONT font;                 /* GUI 所有。次の layout/destroy まで借用 */
    HFONT heading_font;         /* 同上。DeleteObject しない */
} SwPluginGuiLayout;

typedef struct SwPluginGuiSnapshot {
    uint32_t size;
    uint32_t flags;             /* SWPLUGIN_GUI_SNAPSHOT_* */
    SwText plugin_status_json;  /* status.plugins[] の自分の 1 項目 */
    SwText plugin_config_json;  /* { "config": {...}, "fields": [...] } の自分の分 */
} SwPluginGuiSnapshot;

typedef struct SwPluginGuiHost {
    uint32_t size;
    uint32_t abi_major;
    uint32_t abi_minor;
    uint32_t reserved;
    void *gui_context;          /* GUI 所有。create から destroy 終了まで */

    /*
     * 表示中・接続中の自分の UI 操作からのみ同期呼出可。request は JSON
     * オブジェクト 1 行、改行なし。id と expected* はホストが付ける。
     * reply は呼出側所有で容量 65536 バイト以上、実長は *reply_bytes。
     * 返事に終端 NUL は付かない。SWPLUGIN_OK は応答受領を表し、処理の
     * 成否は JSON の ok。ABI エラー時は *reply_bytes = 0。
     * TRANSPORT の後は再送せず、次のスナップショットで実効値を確認する。
     */
    SwResult (SWPLUGIN_CALL *call_ipc)(void *, const SwText *request,
                                      char *reply, uint32_t reply_capacity,
                                      uint32_t *reply_bytes);

    /* UI 操作終了後の再取得を予約する。同じ予約はまとめる。同期再入なし。 */
    SwResult (SWPLUGIN_CALL *request_refresh)(void *);
    /* GUI のホストログにコピー。create/destroy の中からも使用可。 */
    SwResult (SWPLUGIN_CALL *log)(void *, uint32_t level, const SwText *);

    /*
     * 利用者に はい / いいえ を尋ねる（末尾に追加。古いホストには無い。プラグインは
     * size と null を確かめてから使う）。プラグインの操作の処理中（利用者の入力を
     * 処理しているボタンなど）からのみ同期呼出可。message は空でない UTF-8 の文。
     * SWPLUGIN_OK は確認が済んだことを表し、*accepted = 1 がはい、0 がいいえ（閉じた
     * 場合を含む）。それ以外の戻り値のときは *accepted = 0 で、何も送ってはいけない。
     * 確認を出す間、ホストは 1 秒ごとの更新と再取得を止め、閉じたあとに 1 回だけ再取得する。
     */
    SwResult (SWPLUGIN_CALL *confirm)(void *, const SwText *message, uint32_t *accepted);
} SwPluginGuiHost;

typedef struct SwPluginGuiCreate {
    uint32_t size;
    uint32_t reserved;
    HWND parent;                /* GUI 所有。プラグインは破棄しない */
    HMODULE module;             /* この DLL の借用ハンドル。解放しない */
    SwPluginGuiLayout layout;
    const SwPluginGuiHost *host; /* destroy が戻るまで有効 */
} SwPluginGuiCreate;

typedef struct SwPluginGuiView {
    uint32_t size;
    uint32_t reserved;
    HWND child;                 /* WS_CHILD、指定された parent の直接の子 */
    void *view_context;         /* プラグイン所有。destroy で解放 */
} SwPluginGuiView;

typedef struct SwPluginGuiApi {
    uint32_t size;
    uint32_t required_major;
    uint32_t required_minor;
    uint32_t reserved;
    SwText plugin_id;           /* サーバーの宣言と同じ ID。静的領域 */
    SwVersion plugin_version;   /* 製品版。major.minor はサーバーの宣言と一致（patch は違ってよい） */

    /*
     * 全コールバック必須。create は非表示の子を作る。失敗時の部分状態は
     * create 自身が片付ける。成功後は GUI が destroy を一度呼ぶ。
     */
    SwResult (SWPLUGIN_CALL *create)(const SwPluginGuiCreate *, SwPluginGuiView *);
    void (SWPLUGIN_CALL *layout)(void *, const SwPluginGuiLayout *);
    void (SWPLUGIN_CALL *update)(void *, const SwPluginGuiSnapshot *);
    void (SWPLUGIN_CALL *set_visible)(void *, uint32_t visible);
    void (SWPLUGIN_CALL *set_connected)(void *, uint32_t connected);
    /*
     * 子・ツールチップ・タイマー・サブクラス・クラス登録・ビュー所有の GDI
     * をここで片付ける。DLL コードを参照する作業を残さない。
     */
    void (SWPLUGIN_CALL *destroy)(void *);
} SwPluginGuiApi;

typedef SwResult (SWPLUGIN_CALL *SwPluginGuiInit)(SwPluginGuiApi *);

/*
 * GUI の唯一の入口。副作用なしでメタデータと関数表だけ返す。
 * GUI は swplugin_describe / swplugin_init を呼ばない。
 * サーバーはこの入口を呼ばない。ABI major 確認用の先頭 3 フィールドと
 * この入口のシグネチャは固定。
 */
SWPLUGIN_GUI_EXPORT SwResult SWPLUGIN_CALL swplugin_gui_init(SwPluginGuiApi *out);

#pragma pack(pop)

#ifdef __cplusplus
}
#endif

#endif /* SWPLUGIN_GUI_H_INCLUDED */
