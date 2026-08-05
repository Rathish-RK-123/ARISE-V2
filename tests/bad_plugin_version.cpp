#include "arise/wal/plugin_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

static ARISEPluginManifest g_manifest = {
    "BadVersionPlugin",
    "00000000-0000-0000-0000-000000000002",
    "1.0.0",
    ARISE_PLUGIN_ABI_VERSION,
    999, // INVALID API VERSION
    "BadWorkload",
    "MockBackend",
    "MockCapabilities",
    "1.0",
    "Test Author"
};

const ARISEPluginManifest* arise_plugin_manifest(void) {
    return &g_manifest;
}

#ifdef __cplusplus
}
#endif
