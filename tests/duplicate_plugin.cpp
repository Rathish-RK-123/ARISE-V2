#include "arise/wal/plugin_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

// Has same UUID as DummyPlugin!
static ARISEPluginManifest g_manifest = {
    "DuplicatePlugin",
    "00000000-0000-0000-0000-000000000001",
    "1.0.0",
    ARISE_PLUGIN_ABI_VERSION,
    ARISE_PLUGIN_API_VERSION, 
    "DuplicateWorkload",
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
