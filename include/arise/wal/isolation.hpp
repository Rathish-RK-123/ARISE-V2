#pragma once
#include <functional>
#include <sys/types.h>
// Process isolation for workload plugins (contract `plugin_isolation: process`).
// The plugin .so is loaded by arise-plugin-host, a child process; the daemon
// binds the usual C ABI table to proxies that forward to it. A crash ends the
// child only, a call that overruns its deadline is cancelled by killing it, and
// releasing the workload ends it, returning all of its memory and threads.
#include <chrono>
#include <string>
#include <sys/types.h>

namespace arise::wal {

// Values arise_plugin_backend_infer can return besides the plugin's own.
constexpr int kWorkerCrashed = -1001;
constexpr int kWorkerTimeout = -1002;
constexpr int kWorkerRestarted = -1003;  // handles from before a restart are gone

struct IsolationOptions {
    std::string host_path;  // empty: see default_plugin_host_path()
    std::chrono::milliseconds call_timeout{30000};
    std::chrono::milliseconds inference_timeout{30000};
    std::chrono::milliseconds load_timeout{120000};
};

// What the runtime needs to know about an isolated plugin's process.
class PluginWorker {
public:
    virtual ~PluginWorker() = default;
    [[nodiscard]] virtual pid_t pid() const = 0;  // -1 when not running
    // Gives an inference or model load that is under way this long to finish,
    // then kills the worker. Used so a hung backend cannot block shutdown.
    virtual void interrupt(std::chrono::milliseconds grace) = 0;
    // Called with the pid of every worker right after it is started, before it
    // is used. Returning false abandons that worker. The runtime uses it to put
    // each new worker under the workload's resource limits.
    virtual void set_spawn_hook(std::function<bool(pid_t)> hook) = 0;
};

// ARISE_PLUGIN_HOST, else arise-plugin-host beside the running executable.
std::string default_plugin_host_path();

}  // namespace arise::wal
