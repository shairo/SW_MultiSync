// Every plug-in DLL that also offers a screen must report the same id and product version to the
// server (swplugin_describe) and to the GUI (swplugin_gui_init): the GUI opens the screen only on
// an exact match and falls back to the generic table otherwise.
// usage: test_plugin_versions <plugin.dll>...   prints RESULT: ok / RESULT: FAIL
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstring>
#include "../../src/pluginapi/swplugin.h"
#include "../../src/pluginapi/swplugin_gui.h"

int main(int argc, char** argv) {
    int fails = 0, checked = 0;
    for (int i = 1; i < argc; ++i) {
        HMODULE m = LoadLibraryA(argv[i]);
        if (!m) { printf("CHECK FAIL %s: LoadLibrary %lu\n", argv[i], GetLastError()); ++fails; continue; }
        auto describe = (SwPluginDescribe)GetProcAddress(m, "swplugin_describe");
        auto guiInit = (SwPluginGuiInit)GetProcAddress(m, "swplugin_gui_init");
        if (!describe) { printf("CHECK FAIL %s: no swplugin_describe\n", argv[i]); ++fails; FreeLibrary(m); continue; }
        if (!guiInit) { printf("CHECK ok %s: no screen\n", argv[i]); FreeLibrary(m); continue; }
        SwPluginInfo info{}; info.size = sizeof info;
        SwPluginGuiApi gui{}; gui.size = sizeof gui;
        if (describe(&info) != SWPLUGIN_OK || guiInit(&gui) != SWPLUGIN_OK) {
            printf("CHECK FAIL %s: describe or gui_init failed\n", argv[i]); ++fails; FreeLibrary(m); continue;
        }
        const bool sameId = info.id.bytes == gui.plugin_id.bytes && memcmp(info.id.data, gui.plugin_id.data, info.id.bytes) == 0;
        const bool sameVersion = info.version.major == gui.plugin_version.major &&
            info.version.minor == gui.plugin_version.minor && info.version.patch == gui.plugin_version.patch;
        printf("CHECK %s %s: server %u.%u.%u, screen %u.%u.%u%s\n", sameId && sameVersion ? "ok" : "FAIL", argv[i],
               info.version.major, info.version.minor, info.version.patch,
               gui.plugin_version.major, gui.plugin_version.minor, gui.plugin_version.patch, sameId ? "" : " (id differs)");
        if (!sameId || !sameVersion) ++fails;
        ++checked; FreeLibrary(m);
    }
    printf("RESULT: %s (%d with a screen)\n", fails ? "FAIL" : "ok", checked);
    return fails ? 1 : 0;
}
