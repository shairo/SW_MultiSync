#ifndef WEBMAP_FAKE_ORDERS_API_H_INCLUDED
#define WEBMAP_FAKE_ORDERS_API_H_INCLUDED

#include "../../src/pluginapi/swplugin.h"

#define WM_FAKE_ALIAS       1u
#define WM_FAKE_PARK        2u
#define WM_FAKE_STANDBY     3u
#define WM_FAKE_MAX_ORDERS 384u

#pragma pack(push, 8)
typedef struct WmFakeOrderV1 {
    uint32_t size;
    uint32_t kind;
    uint32_t vehicle_id;
    uint32_t target_id;
} WmFakeOrderV1;

typedef struct WmFakeOrdersSnapshotV1 {
    uint32_t size;
    uint32_t count;
    uint64_t serial;
    uint64_t world_generation;
    uint32_t received_tick;
    uint32_t received_tick_known;
    uint32_t k_known;
    uint32_t reserved;
    int64_t k_ticks;
} WmFakeOrdersSnapshotV1;

typedef struct WmFakeOrdersApiV1 {
    uint32_t size;
    uint32_t reserved;
    SwResult (SWPLUGIN_CALL *read)(void *provider_context,
        uint64_t after_serial, WmFakeOrdersSnapshotV1 *out,
        WmFakeOrderV1 *orders, uint32_t capacity);
} WmFakeOrdersApiV1;
#pragma pack(pop)

#endif
