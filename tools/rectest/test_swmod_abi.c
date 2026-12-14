#include "../../src/modapi/swmod.h"
#include <stddef.h>

typedef char assert_text_size[(sizeof(SwText) == 16) ? 1 : -1];
typedef char assert_world_tick_size[(sizeof(SwWorldTick) == 24) ? 1 : -1];
typedef char assert_game_pose_size[(sizeof(SwGamePose) == 72) ? 1 : -1];
typedef char assert_game_pose_position[(offsetof(SwGamePose, position_m) == 32) ? 1 : -1];
typedef char assert_external_pose_size[(sizeof(SwExternalPose) == 56) ? 1 : -1];
typedef char assert_external_pose_quat[(offsetof(SwExternalPose, native_q) == 40) ? 1 : -1];
typedef char assert_transform_size[(sizeof(SwTransform) == 48) ? 1 : -1];
typedef char assert_appearance_size[(sizeof(SwAppearance) == 104) ? 1 : -1];
typedef char assert_body_pose_size[(sizeof(SwBodyPose) == 72) ? 1 : -1];
typedef char assert_config_def_size[(sizeof(SwConfigDef) == 136) ? 1 : -1];
typedef char assert_value_size[(sizeof(SwValue) == 64) ? 1 : -1];
typedef char assert_host_api_size[(sizeof(SwHostApi) == 152) ? 1 : -1];
typedef char assert_mod_api_size[(sizeof(SwModApi) == 136) ? 1 : -1];
typedef char assert_api_offsets[(offsetof(SwHostApi, put_external) == 88 && offsetof(SwModApi, on_config) == 128) ? 1 : -1];

int main(void) { return (int)(sizeof(SwHostApi) + sizeof(SwModApi) == 288 ? 0 : 1); }
