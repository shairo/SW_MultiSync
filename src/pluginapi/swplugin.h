#ifndef SWPLUGIN_H_INCLUDED
#define SWPLUGIN_H_INCLUDED

#include <stdint.h>

#if !defined(_WIN64) || !(defined(_M_X64) || defined(__x86_64__))
#error SWPLUGIN requires Windows x64
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define SWPLUGIN_CALL __cdecl
#if defined(SWPLUGIN_BUILD_DLL)
#define SWPLUGIN_EXPORT __declspec(dllexport)
#else
#define SWPLUGIN_EXPORT
#endif

#define SWPLUGIN_ABI_MAJOR 1u
#define SWPLUGIN_ABI_MINOR 1u

typedef int32_t SwResult;
#define SWPLUGIN_OK                 ((SwResult) 0)
#define SWPLUGIN_E_INVALID          ((SwResult)-1)
#define SWPLUGIN_E_UNSUPPORTED      ((SwResult)-2)
#define SWPLUGIN_E_ABI              ((SwResult)-3)
#define SWPLUGIN_E_PHASE            ((SwResult)-4)
#define SWPLUGIN_E_CONFLICT         ((SwResult)-5)
#define SWPLUGIN_E_LIMIT            ((SwResult)-6)
#define SWPLUGIN_E_NOT_FOUND        ((SwResult)-7)
#define SWPLUGIN_E_NO_TEMPLATE      ((SwResult)-8)
#define SWPLUGIN_E_IDLE             ((SwResult)-9)
#define SWPLUGIN_E_HEAVY_NOT_ZERO   ((SwResult)-10)
#define SWPLUGIN_E_OLD              ((SwResult)-11)
#define SWPLUGIN_E_INTERNAL         ((SwResult)-12)

#define SWPLUGIN_CAP_EXTERNAL       UINT64_C(0x01)
#define SWPLUGIN_CAP_APPEARANCE     UINT64_C(0x02)
#define SWPLUGIN_CAP_BODY_POSE      UINT64_C(0x04)

#define SWPLUGIN_DEP_OPTIONAL       1u

#define SWPLUGIN_REMOVE_PEER        1u
#define SWPLUGIN_REMOVE_WORLD       2u
#define SWPLUGIN_RESET_REWIND       1u
#define SWPLUGIN_RESET_WRAP         2u

#define SWPLUGIN_CFG_BOOL           1u
#define SWPLUGIN_CFG_I32            2u
#define SWPLUGIN_CFG_F64            3u
#define SWPLUGIN_CFG_SHOW           1u
#define SWPLUGIN_CFG_INITIAL        1u
#define SWPLUGIN_CFG_SET            2u
#define SWPLUGIN_CFG_RELOAD         3u

#define SWPLUGIN_VALUE_BOOL         1u
#define SWPLUGIN_VALUE_I64          2u
#define SWPLUGIN_VALUE_U64          3u
#define SWPLUGIN_VALUE_F64          4u
#define SWPLUGIN_VALUE_TEXT         5u
#define SWPLUGIN_VALUE_U64_ARRAY    6u

#define SWPLUGIN_VIEW_CLEAR         0u
#define SWPLUGIN_VIEW_FOLLOW        1u
#define SWPLUGIN_VIEW_WORLD         2u
#define SWPLUGIN_VIEW_SELF_OFFSET   3u

#define SWPLUGIN_LOG_INFO           1u
#define SWPLUGIN_LOG_WARNING        2u
#define SWPLUGIN_LOG_ERROR          3u

#define SWPLUGIN_MAX_IPC_BYTES        65536u
#define SWPLUGIN_MAX_PLUGINS          16u
#define SWPLUGIN_MAX_DEPENDENCIES     16u
#define SWPLUGIN_MAX_INTERFACES       16u
#define SWPLUGIN_MAX_INTERFACE_BYTES  4096u
#define SWPLUGIN_MAX_COMMANDS         16u
#define SWPLUGIN_MAX_CONFIG_KEYS      16u
#define SWPLUGIN_MAX_STATUS_ROWS      16u

/*
 * Windows x64、MS ABI、最大 8 バイト境界、IEEE-754。C++ 型、例外、解放責任は
 * ABI をまたがない。各構造体は size で始まる。出力の呼出側は容量を設定し、
 * 提供側は容量以内を書いて初期化済みのサイズを返す。受取側は確認した
 * 範囲だけを読む。未使用フィールド、予約フィールド、未知の入力ビットは 0。
 *
 * SwText の bytes は終端を含まない UTF-8 バイト数。埋込み NUL は不可。
 * 空文字列は {sizeof(SwText), 0, NULL}。特記のない借用データは呼出中だけ
 * 有効。呼出後に要る内容は受取側がコピーする。
 *
 * describe、init、全サーバーコールバックはホストが状態ロックを持って
 * 同期的に呼ぶ。スレッドは呼出元により異なる。ホスト API は自分の
 * コールバックが実行中の同じスレッドで、自分の context に対してだけ使う。
 * 待機、ファイル I/O、スレッド生成、ホストへの IPC 再入を行わない。
 *
 * ゲーム tick はワールド世代内の値。近接 tick は符号付き 32 ビット差で比較。
 * 外部入力の時計や単調ミリ秒時計への変換は暗黙には行われない。
 */
#pragma pack(push, 8)

typedef struct SwText {
    uint32_t size;
    uint32_t bytes;
    const char *data;
} SwText;

typedef struct SwVersion {
    uint32_t size;
    uint32_t major;
    uint32_t minor;
    uint32_t patch;
} SwVersion;

typedef struct SwPluginDependency {
    uint32_t size;
    uint32_t flags;             /* 0 = 必須、SWPLUGIN_DEP_OPTIONAL = 任意 */
    SwText id;
    SwVersion minimum_version;  /* プラグイン製品版の下限、下限を含む */
} SwPluginDependency;

typedef struct SwPluginInfo {
    uint32_t size;
    uint32_t required_major;    /* サーバー ABI */
    uint32_t required_minor;
    uint32_t dependency_count;
    uint64_t required_capabilities;
    SwVersion version;          /* プラグイン製品版 */
    SwText id;                  /* [a-z][a-z0-9_]{0,31}、Windows 予約名を除く */
    SwText name;                /* 表示名 */
    const SwPluginDependency *dependencies; /* v1.0 の固定配列、0 件なら NULL */
} SwPluginInfo;

typedef struct SwWorldTick {
    uint32_t size;
    uint32_t known;             /* 0 = 未観測。既知なら tick = 0 も有効 */
    uint32_t tick;
    uint32_t reserved;
    uint64_t generation;
} SwWorldTick;

typedef struct SwWorldReset {
    uint32_t size;
    uint32_t reason;            /* SWPLUGIN_RESET_* */
    uint32_t previous_tick;
    uint32_t new_tick;
    uint64_t generation;        /* 照会からも新しい世代が見える */
} SwWorldReset;

typedef struct SwGamePose {
    uint32_t size;
    uint32_t vehicle_id;        /* ゲームの車両 ID */
    uint64_t peer_id;           /* 元の送信先 SteamID64 */
    uint32_t tick;              /* 元の msgType 18 */
    uint16_t x_ticks;           /* 生の X。中継に使える範囲は 1..720 */
    uint16_t body_count;
    uint16_t heavy_index;       /* 車両内の 0 始まりの番号 */
    uint8_t flag;
    uint8_t idle;               /* X が 1..720 の範囲外なら 1 */
    double position_m[3];       /* heavy のゲーム座標 X/Y/Z、+Y が上 */
    float native_q[4];          /* ゲーム電文上の順のまま */
} SwGamePose;

typedef struct SwVehicleRemoved {
    uint32_t size;
    uint32_t vehicle_id;
    uint32_t scope;             /* PEER = 0x2C、WORLD = 0x38 */
    uint32_t tick;              /* 元の type-8 フレーム */
    uint64_t peer_id;           /* 削除レコードが届いた受け手 */
} SwVehicleRemoved;

typedef struct SwVehicleInfo {
    uint32_t size;
    uint32_t vehicle_id;
    uint32_t has_template;
    uint32_t idle;
    uint32_t native_tick;       /* 保持中の最新ネイティブ姿勢 */
    uint16_t body_count;
    uint16_t heavy_index;
} SwVehicleInfo;

typedef struct SwExternalPose {
    uint32_t size;
    uint32_t vehicle_id;
    uint32_t tick;              /* サンプルの世界 tick。v1 は 0 を拒否 */
    int32_t gap_ticks;          /* 本体は 1..720 に制限する */
    double position_m[3];       /* body 0 の世界座標 X/Y/Z、メートル */
    float native_q[4];          /* 単位四元数、ゲーム電文上の順 */
} SwExternalPose;

typedef struct SwExternalCounters {
    uint32_t size;
    uint32_t reserved;
    uint64_t samples;           /* 中継履歴に受理した入力 */
    uint64_t no_template;
    uint64_t idle;
    uint64_t heavy_not_zero;
    uint64_t old;
    uint64_t dropped;
    uint64_t gone;              /* 受け手側にネイティブ入力が長くない */
    uint64_t stale;
    uint64_t handback;
    uint64_t empty_stops;       /* 本体全体。他の項目は呼出元の所有分 */
    uint64_t sent_entries;      /* Steam が受理した外部元データ由来の追記 */
    uint64_t last_sent_age_ms;  /* 本体の単調時計。未送信は UINT64_MAX */
} SwExternalCounters;

/*
 * APPEARANCE は要求 ABI 1.1 以上かつ CAP_APPEARANCE を受けた DLL で使用可。
 * 要求 ABI 1.0 の DLL には従来の予約動作を返す。BODY_POSE は予約。
 * q_xyzw は Hamilton 積の単位四元数。
 * R(q) はローカルから親座標への回転。位置はゲーム X/Y/Z、メートル。
 */
typedef struct SwTransform {
    uint32_t size;
    uint32_t reserved;
    double position_m[3];
    float q_xyzw[4];
} SwTransform;

typedef struct SwAppearance {
    uint32_t size;
    uint32_t vehicle_id;
    uint32_t mode;              /* SWPLUGIN_VIEW_* */
    uint32_t target_id;         /* FOLLOW のみ、別の車両 */
    uint32_t expires_tick;      /* 同じワールド世代の排他的期限。CLEAR では無視 */
    uint32_t reserved;
    SwTransform transform;     /* WORLD: 絶対姿勢。
                                 * FOLLOW: 対象のローカル座標での位置と相対回転。
                                 * SELF_OFFSET: 世界座標での移動、元の回転に右から合成。
                                 * CLEAR: 無視。 */
    double world_offset_m[3];   /* FOLLOW のみ、ローカル位置の回転後に加算 */
    double trail_m;             /* FOLLOW のみ。進行方向と逆に引く距離、>= 0。
                                 * 連続する二点から方向を取れなければ 0。 */
} SwAppearance;

typedef struct SwBodyPose {
    uint32_t size;
    uint32_t vehicle_id;
    uint32_t sample_tick;
    uint32_t expires_tick;      /* 排他的期限 */
    uint16_t body_index;        /* 0 始まり、reference_index と異なる */
    uint16_t reference_index;
    uint32_t reserved;
    SwTransform relative;      /* 参照 body の軸における相対姿勢 */
} SwBodyPose;

typedef struct SwConfigDef {
    uint32_t size;
    uint32_t type;              /* SWPLUGIN_CFG_*、ABI 上の値は double */
    uint32_t flags;             /* SWPLUGIN_CFG_SHOW */
    uint32_t reserved;
    SwText key;                 /* ローカル名。IPC では <id>.<key> */
    SwText label;               /* 日本語 */
    SwText help;                /* 日本語、空可 */
    double default_value;
    double min_value;           /* 境界を含む */
    double max_value;           /* BOOL は min=0、max=1 */
} SwConfigDef;

/*
 * 設定項目の表。swplugin_init より前に、副作用なしで得られる。GUI はサーバーが
 * 無くても、この表から項目を作って設定を編集する。本体は init 後の登録が
 * この表と項目ごとに一致しなければ読み込みを失敗にする。
 * id と version は swplugin_describe と同じ値。items は DLL の静的領域。
 * count が 0 のとき items は NULL 可。
 */
typedef struct SwConfigTable {
    uint32_t size;
    uint32_t count;
    SwText id;
    SwVersion version;
    const SwConfigDef *items;
} SwConfigTable;

typedef struct SwConfigChange {
    uint32_t size;
    uint32_t reason;            /* SWPLUGIN_CFG_INITIAL / SET / RELOAD */
    SwText key;
    double value;
} SwConfigChange;

typedef struct SwStatusRow {
    uint32_t size;
    uint32_t reserved;
    SwText key;                 /* ローカルの固定 ID。表示順は登録順 */
    SwText label;               /* 日本語 */
} SwStatusRow;

typedef struct SwValue {
    uint32_t size;
    uint32_t type;              /* SWPLUGIN_VALUE_* */
    int64_t i64;                /* I64 または BOOL (0/1) */
    uint64_t u64;
    double f64;                 /* 有限値 */
    SwText text;
    const uint64_t *u64_items;  /* write_field が戻るまで借用 */
    uint32_t count;             /* U64_ARRAY は最大 32 要素 */
    uint32_t reserved;
} SwValue;

typedef struct SwWriteSink SwWriteSink; /* 渡されたコールバック内だけ有効 */

typedef struct SwIpcRequest {
    uint32_t size;
    uint32_t reserved;
    SwText command;
    SwText line;                /* 元の JSON オブジェクト 1 行、改行なし */
    SwWriteSink *reply;
} SwIpcRequest;

/*
 * 名前つきインターフェースの表は提供側が所有する C の関数表。
 * 先頭は uint32_t size (= table_bytes)。残りの形・引数・結果は提供側が
 * 公開するヘッダーで規定する。8 バイト以下のアラインメントを使う。
 */
typedef struct SwInterfaceDef {
    uint32_t size;
    uint32_t table_bytes;
    SwVersion version;          /* インターフェース固有の版 */
    SwText name;                /* 提供プラグイン内の固定名 */
    const void *table;           /* 不変。登録から提供側 shutdown まで有効 */
    void *provider_context;     /* 提供側所有。同じ寿命 */
} SwInterfaceDef;

typedef struct SwInterfaceView {
    uint32_t size;
    uint32_t table_bytes;
    SwVersion version;
    const void *table;
    void *provider_context;
} SwInterfaceView;

/*
 * 同期借用。visit 中だけ table/context を使える。コピーした関数ポインタ
 * や提供側メモリも保存・返却禁止。関数がデータを渡す場合は呼出側バッファへ
 * 書く。visit と提供側関数の実行中は、双方ともホスト API の再入禁止。
 * 提供側関数は自分で例外を結果に変換する。visit の結果は呼出元へ返る。
 */
typedef SwResult (SWPLUGIN_CALL *SwInterfaceVisit)(void *user,
                                                  const SwInterfaceView *view);

typedef struct SwHostApi {
    uint32_t size;
    uint32_t abi_major;
    uint32_t abi_minor;
    uint32_t reserved;
    uint64_t capabilities;
    void *host_context;         /* 本体所有。init から shutdown 終了まで */

    /* init 専用。本体が宣言の文字列と値をコピーする。 */
    SwResult (SWPLUGIN_CALL *register_command)(void *, const SwText *);
    SwResult (SWPLUGIN_CALL *register_config)(void *, const SwConfigDef *);
    SwResult (SWPLUGIN_CALL *register_status_row)(void *, const SwStatusRow *);

    /* 自分の任意のコールバック。出力は呼出側所有。 */
    SwResult (SWPLUGIN_CALL *get_world_tick)(void *, SwWorldTick *);
    SwResult (SWPLUGIN_CALL *get_vehicle)(void *, uint32_t, SwVehicleInfo *);
    SwResult (SWPLUGIN_CALL *get_external_counters)(void *, SwExternalCounters *);
    SwResult (SWPLUGIN_CALL *log)(void *, uint32_t, const SwText *);

    /*
     * ゲーム通知と on_ipc で使う。drop 系は on_config からも使える。
     * init、on_status、shutdown での変更は禁止。投入成功時だけ所有権を獲得。
     * drop は呼出元の所有分だけを破棄し、繰り返してもよい。
     */
    SwResult (SWPLUGIN_CALL *put_external)(void *, const SwExternalPose *);
    SwResult (SWPLUGIN_CALL *drop_external)(void *, uint32_t);
    SwResult (SWPLUGIN_CALL *drop_all_external)(void *);
    /* 登録はゲーム通知/on_ipc。CLEAR は on_config でも使用可。
     * 登録成功で呼出元が所有。CLEAR は所有分のみ。受け手への送信は非同期。
     */
    SwResult (SWPLUGIN_CALL *set_appearance)(void *, const SwAppearance *);
    SwResult (SWPLUGIN_CALL *put_body_pose)(void *, const SwBodyPose *);
    SwResult (SWPLUGIN_CALL *clear_body_pose)(void *, uint32_t, uint16_t);

    /*
     * write_field は on_ipc / on_status の自分のシンクだけを使う。
     * IPC 応答の ok、id、instance は本体所有。write_row は on_status 専用。
     * 同じ名前をシンク内で二度書くことはできない。
     */
    SwResult (SWPLUGIN_CALL *write_field)(void *, SwWriteSink *,
                                         const SwText *, const SwValue *);
    SwResult (SWPLUGIN_CALL *write_row)(void *, SwWriteSink *,
                                       const SwText *, const SwText *);

    /*
     * 自分の登録済みローカルキーの実効値。初期設定の通知開始以降、
     * shutdown を含む自分のコールバック内で使用可。
     * on_config からは一括反映済みの値が全キーについて見える。
     */
    SwResult (SWPLUGIN_CALL *get_config)(void *, const SwText *, double *);

    /* init 専用。本体はメタデータと名前をコピーし、table/context を借りる。 */
    SwResult (SWPLUGIN_CALL *register_interface)(void *, const SwInterfaceDef *);

    /*
     * init、ゲーム通知、on_ipc、on_config で、解決済みの宣言依存だけ使用可。
     * 版は major 一致かつ提供する (minor,patch) >= 要求する (minor,patch)。
     * min_table_bytes も検査する。任意未解決・名前なしは NOT_FOUND、
     * 版・サイズ不足は ABI。不正な段階や宣言外の照会では visit を呼ばない。
     */
    SwResult (SWPLUGIN_CALL *with_interface)(void *, const SwText *provider_id,
                                            const SwText *name,
                                            const SwVersion *minimum,
                                            uint32_t min_table_bytes,
                                            SwInterfaceVisit visit, void *user);
} SwHostApi;

typedef struct SwPluginApi {
    uint32_t size;
    uint32_t reserved;
    void *plugin_context;       /* プラグイン所有。shutdown で解放 */

    void (SWPLUGIN_CALL *shutdown)(void *);
    /* 完全に読めた元の ch2 msgType 18。受け手ごと、入力順、relay 観測前。 */
    void (SWPLUGIN_CALL *on_game_pose)(void *, const SwGamePose *);
    /* 完全に読めた type-8。対応する relay の削除処理後。重複しうる。 */
    void (SWPLUGIN_CALL *on_vehicle_removed)(void *, const SwVehicleRemoved *);
    /* 本体がリセットを通知する場合、旧状態廃棄後、新世代の tick 通知前。 */
    void (SWPLUGIN_CALL *on_world_reset)(void *, const SwWorldReset *);
    /* type-8 時計の初回確定と前進時。 */
    void (SWPLUGIN_CALL *on_tick)(void *, const SwWorldTick *);
    /* 登録コマンドがある場合は必須。INVALID は文字列 error を返せる。 */
    SwResult (SWPLUGIN_CALL *on_ipc)(void *, const SwIpcRequest *);
    void (SWPLUGIN_CALL *on_status)(void *, SwWriteSink *);
    /* 初回は登録順に全件。以降は一括確定後、変わったキーだけ登録順。 */
    void (SWPLUGIN_CALL *on_config)(void *, const SwConfigChange *);
} SwPluginApi;

typedef SwResult (SWPLUGIN_CALL *SwPluginDescribe)(SwPluginInfo *);
typedef SwResult (SWPLUGIN_CALL *SwPluginInit)(const SwHostApi *, SwPluginApi *);

/*
 * 依存解決前の宣言専用。副作用なし。文字列・配列は DLL の静的領域に置く。
 * 本体は戻り後にコピーする。ABI major 変更後も、異版を拒否できるよう
 * この関数のシグネチャと size / required_major / required_minor は固定。
 */
SWPLUGIN_EXPORT SwResult SWPLUGIN_CALL swplugin_describe(SwPluginInfo *out);

/*
 * 依存先が有効化された後に呼ぶ。host は shutdown 終了まで借用可。
 * SWPLUGIN_OK では安全な shutdown を必ず返す。初期化が失敗して OK 以外を
 * 返す場合、部分的に確保したものはプラグイン自身が戻る前に解放する。
 * 本体が OK 後の検証で拒否した場合、表と shutdown が ABI 上有効なら
 * 本体が shutdown を一度呼ぶ。その他の任意コールバックは NULL 可。
 */
SWPLUGIN_EXPORT SwResult SWPLUGIN_CALL swplugin_init(const SwHostApi *host,
                                                   SwPluginApi *out);

/*
 * 設定項目の表。副作用なし、swplugin_init より前・サーバーなしでも呼べる。
 * init の登録は、この表と同じ項目を同じ順で行うこと。
 * 本体は ABI 版を見ず、この関数の不在も読み込み失敗にする。
 */
SWPLUGIN_EXPORT SwResult SWPLUGIN_CALL swplugin_config_table(SwConfigTable *out);

#pragma pack(pop)

#ifdef __cplusplus
}
#endif

#endif /* SWPLUGIN_H_INCLUDED */
