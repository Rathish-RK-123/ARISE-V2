#include "arise/wal/plugin_abi.h"
#ifdef __cplusplus
extern "C" {
#endif
// Intentionally omitting required exports to simulate missing symbols
const ARISEPluginManifest* arise_plugin_manifest(void) { return nullptr; }
#ifdef __cplusplus
}
#endif
