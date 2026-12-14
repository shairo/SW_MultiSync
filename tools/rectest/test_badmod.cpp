#include "../../src/modapi/swmod.h"
#include <windows.h>

#if defined(TEST_BAD_ABI)
extern "C" __declspec(dllexport) SwResult SWMOD_CALL swmod_init(const SwHostApi* host, SwModApi* out) {
    if (!host || !out || out->size < sizeof(SwModApi)) return SWMOD_E_ABI;
    SwModApi m{}; m.size = sizeof m; m.required_major = SWMOD_ABI_MAJOR + 1;
    *out = m; return SWMOD_OK;
}
#else
extern "C" BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
#endif
