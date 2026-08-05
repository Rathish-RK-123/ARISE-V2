#include "arise/wal/plugin_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

static ARISEPluginManifest g_manifest = {
    "BadABIPlugin",
    "00000000-0000-0000-0000-000000000003",
    "1.0.0",
    999, // INVALID ABI VERSION
    ARISE_PLUGIN_API_VERSION, 
    "BadABIWorkload",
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
