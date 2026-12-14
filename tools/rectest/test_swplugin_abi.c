#include "../../src/pluginapi/swplugin.h"
#include <stddef.h>

typedef char assert_text_size[(sizeof(SwText) == 16) ? 1 : -1];
typedef char assert_version_size[(sizeof(SwVersion) == 16) ? 1 : -1];
typedef char assert_dependency_size[(sizeof(SwPluginDependency) == 40) ? 1 : -1];
typedef char assert_plugin_info_size[(sizeof(SwPluginInfo) == 80) ? 1 : -1];
typedef char assert_plugin_info_offsets[(offsetof(SwPluginInfo, version) == 24 &&
    offsetof(SwPluginInfo, id) == 40 && offsetof(SwPluginInfo, dependencies) == 72) ? 1 : -1];
typedef char assert_game_pose_size[(sizeof(SwGamePose) == 72) ? 1 : -1];
typedef char assert_game_pose_offsets[(offsetof(SwGamePose, position_m) == 32 &&
    offsetof(SwGamePose, native_q) == 56) ? 1 : -1];
typedef char assert_config_def_size[(sizeof(SwConfigDef) == 88) ? 1 : -1];
typedef char assert_config_def_offsets[(offsetof(SwConfigDef, key) == 16 &&
    offsetof(SwConfigDef, default_value) == 64) ? 1 : -1];
typedef char assert_transform_size[(sizeof(SwTransform) == 48) ? 1 : -1];
typedef char assert_appearance_size[(sizeof(SwAppearance) == 104) ? 1 : -1];
typedef char assert_appearance_offsets[(offsetof(SwAppearance, transform) == 24 &&
    offsetof(SwAppearance, world_offset_m) == 72 && offsetof(SwAppearance, trail_m) == 96) ? 1 : -1];
typedef char assert_host_api_size[(sizeof(SwHostApi) == 176) ? 1 : -1];
typedef char assert_host_api_offsets[(offsetof(SwHostApi, put_external) == 88 &&
    offsetof(SwHostApi, set_appearance) == 112 && offsetof(SwHostApi, get_config) == 152 &&
    offsetof(SwHostApi, with_interface) == 168) ? 1 : -1];
typedef char assert_plugin_api_size[(sizeof(SwPluginApi) == 80) ? 1 : -1];
typedef char assert_plugin_api_offsets[(offsetof(SwPluginApi, shutdown) == 16 &&
    offsetof(SwPluginApi, on_config) == 72) ? 1 : -1];

int main(void) {
    return (int)(sizeof(SwAppearance) + sizeof(SwTransform) + sizeof(SwHostApi) == 328 ? 0 : 1);
}
