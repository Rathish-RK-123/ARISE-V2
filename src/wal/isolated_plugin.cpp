// Daemon side of plugin process isolation. See arise/wal/isolation.hpp.
#include "arise/wal/plugin_manager.hpp"
#include "isolation_wire.hpp"

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <map>
#include <mutex>
#include <poll.h>
#include <set>
#include <spawn.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

extern char** environ;

namespace arise::wal {
namespace {

using wire::Op;
using Clock = std::chrono::steady_clock;

std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

struct Reply {
    std::int32_t status{kWorkerCrashed};
    wire::Reader body{{}};
    bool delivered{false};
};

enum class Received { Ok, Closed, TimedOut };

class Worker final : public PluginWorker {
public:
    Worker(std::filesystem::path plugin, IsolationOptions options, std::shared_ptr<Logger> logger)
        : plugin_(std::move(plugin)), options_(std::move(options)), logger_(std::move(logger)) {}
    ~Worker() override { quit(); }

    pid_t pid() const override { return dead_ ? -1 : pid_.load(); }
    void interrupt(const std::chrono::milliseconds grace) override { interrupt_at_ = now_ms() + grace.count(); }
    void set_spawn_hook(std::function<bool(pid_t)> hook) override {
        std::lock_guard lock(hook_mutex_);
        spawn_hook_ = std::move(hook);
    }

    const ARISEPluginManifest* manifest() const { return &manifest_; }
    bool has(const std::string& symbol) const { return symbols_.contains(symbol); }
    std::uint32_t generation() const { return generation_; }
    const IsolationOptions& options() const { return options_; }

    bool launch() {
        std::lock_guard data(data_mutex_);
        return spawn_locked();
    }

    // A lifecycle or inference request. Restarts a dead worker first unless
    // told not to (handles from the old one would be meaningless).
    Reply call(const Op op, const wire::Writer& args, const std::chrono::milliseconds timeout,
               const bool may_restart, const bool interruptible = false) {
        std::lock_guard data(data_mutex_);
        if (dead_ || data_fd_ < 0) {
            if (!may_restart) return {kWorkerRestarted};
            if (!spawn_locked() || !replay_locked()) return {kWorkerCrashed};
        }
        return exchange_locked(op, args, timeout, interruptible);
    }

    // Probes and actions. Never restarts, and works while call() is busy.
    Reply control(const Op op, const wire::Writer& args) {
        std::lock_guard control(control_mutex_);
        if (dead_ || control_fd_ < 0) return {};
        Reply reply = transfer(control_fd_, op, args, std::chrono::seconds(5), false);
        if (!reply.delivered) abandon(reply.status == kWorkerTimeout ? "did not answer a probe" : "closed its probe channel");
        return reply;
    }

    void remember_initialized() { initialized_ = true; }
    void remember_configuration(std::string config) { configuration_ = std::move(config); }
    void remember_acquired(const bool value) { acquired_ = value; if (value) interrupt_at_ = 0; }
    void remember_started(const bool value) { started_ = value; }

    // Ends the worker; the next call that needs one starts a fresh process.
    void quit() {
        std::lock_guard data(data_mutex_);
        if (!dead_ && data_fd_ >= 0) exchange_locked(Op::Quit, {}, std::chrono::seconds(5), false);
        reap_locked(std::chrono::seconds(2));
    }

    // Nothing to restart into: forget what a replay would re-establish.
    void forget_ownership() { acquired_ = false; started_ = false; }

private:
    bool run_spawn_hook(const pid_t child) {
        std::function<bool(pid_t)> hook;
        {
            std::lock_guard lock(hook_mutex_);
            hook = spawn_hook_;
        }
        return !hook || hook(child);
    }
    void abandon(const std::string& why) {
        if (dead_.exchange(true)) return;
        const pid_t child = pid_.load();
        if (child > 0) ::kill(child, SIGKILL);
        logger_->log(LogLevel::error, "PluginIsolation", "plugin worker " + why + ": " + plugin_.filename().string());
    }

    Received receive(const int fd, std::uint8_t* at, std::size_t size, const Clock::time_point deadline,
                     const bool interruptible) const {
        while (size != 0) {
            const auto interrupt_at = interrupt_at_.load();
            if (Clock::now() >= deadline || (interruptible && interrupt_at != 0 && now_ms() >= interrupt_at)) {
                return Received::TimedOut;
            }
            pollfd watch{fd, POLLIN, 0};
            const int ready = ::poll(&watch, 1, 50);
            if (ready < 0 && errno != EINTR) return Received::Closed;
            if (ready <= 0) continue;
            const auto got = ::recv(fd, at, size, 0);
            if (got < 0 && errno == EINTR) continue;
            if (got <= 0) return Received::Closed;
            at += got;
            size -= static_cast<std::size_t>(got);
        }
        return Received::Ok;
    }

    Received receive_frame(const int fd, std::vector<std::uint8_t>& payload, const std::chrono::milliseconds timeout,
                           const bool interruptible) const {
        const auto deadline = Clock::now() + timeout;
        std::uint32_t size = 0;
        auto result = receive(fd, reinterpret_cast<std::uint8_t*>(&size), sizeof size, deadline, interruptible);
        if (result != Received::Ok) return result;
        if (size > wire::kMaxFrame) return Received::Closed;
        payload.resize(size);
        return receive(fd, payload.data(), size, deadline, interruptible);
    }

    Reply transfer(const int fd, const Op op, const wire::Writer& args, const std::chrono::milliseconds timeout,
                   const bool interruptible) const {
        wire::Writer request;
        request.put<std::uint8_t>(static_cast<std::uint8_t>(op));
        auto frame = request.data();
        frame.insert(frame.end(), args.data().begin(), args.data().end());
        if (!wire::send_frame(fd, frame)) return {kWorkerCrashed};
        std::vector<std::uint8_t> payload;
        const auto received = receive_frame(fd, payload, timeout, interruptible);
        if (received != Received::Ok) return {received == Received::TimedOut ? kWorkerTimeout : kWorkerCrashed};
        Reply reply{0, wire::Reader(std::move(payload)), true};
        reply.status = reply.body.get<std::int32_t>();
        return reply;
    }

    Reply exchange_locked(const Op op, const wire::Writer& args, const std::chrono::milliseconds timeout,
                          const bool interruptible) {
        Reply reply = transfer(data_fd_, op, args, timeout, interruptible);
        if (!reply.delivered && op != Op::Quit) {
            abandon(reply.status == kWorkerTimeout
                        ? "was cancelled after " + std::to_string(timeout.count()) + " ms or on shutdown"
                        : "crashed" + exit_description());
            reap_locked(std::chrono::seconds(2));
        }
        return reply;
    }

    std::string exit_description() {
        const pid_t child = pid_.load();
        for (int attempt = 0; child > 0 && attempt < 100; ++attempt) {
            int status = 0;
            const auto done = ::waitpid(child, &status, WNOHANG);
            if (done == child) {
                pid_ = -1;
                if (WIFSIGNALED(status)) return " (signal " + std::to_string(WTERMSIG(status)) + ")";
                return " (exit status " + std::to_string(WEXITSTATUS(status)) + ")";
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return "";
    }

    void reap_locked(const std::chrono::milliseconds patience) {
        std::lock_guard control(control_mutex_);
        for (int* fd : {&data_fd_, &control_fd_}) {
            if (*fd >= 0) ::close(*fd);
            *fd = -1;
        }
        const pid_t child = pid_.exchange(-1);
        if (child > 0) {
            const auto deadline = Clock::now() + patience;
            int status = 0;
            while (::waitpid(child, &status, WNOHANG) == 0) {
                if (Clock::now() >= deadline) {
                    ::kill(child, SIGKILL);
                    ::waitpid(child, &status, 0);
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
        dead_ = true;
    }

    bool spawn_locked() {
        reap_locked(std::chrono::seconds(1));
        const std::string host = options_.host_path.empty() ? default_plugin_host_path() : options_.host_path;
        int data[2]{-1, -1}, control[2]{-1, -1};
        if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, data) != 0 ||
            ::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, control) != 0) {
            for (const int fd : {data[0], data[1]}) if (fd >= 0) ::close(fd);
            return false;
        }
        // Move the child's ends out of the way of the fixed numbers they become.
        const int child_data = ::fcntl(data[1], F_DUPFD_CLOEXEC, 10);
        const int child_control = ::fcntl(control[1], F_DUPFD_CLOEXEC, 10);
        ::close(data[1]);
        ::close(control[1]);
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_adddup2(&actions, child_data, wire::kDataFd);
        posix_spawn_file_actions_adddup2(&actions, child_control, wire::kControlFd);
        posix_spawn_file_actions_addclosefrom_np(&actions, wire::kControlFd + 1);
        std::string plugin = plugin_.string();
        std::string program = host;
        char* arguments[] = {program.data(), plugin.data(), nullptr};
        pid_t child = -1;
        const int error = ::posix_spawn(&child, host.c_str(), &actions, nullptr, arguments, environ);
        posix_spawn_file_actions_destroy(&actions);
        ::close(child_data);
        ::close(child_control);
        if (error != 0) {
            ::close(data[0]);
            ::close(control[0]);
            logger_->log(LogLevel::error, "PluginIsolation", "cannot start " + host + ": " + std::strerror(error));
            return false;
        }
        {
            std::lock_guard lock(control_mutex_);
            data_fd_ = data[0];
            control_fd_ = control[0];
            pid_ = child;
            dead_ = false;
            ++generation_;
        }
        if (!run_spawn_hook(child)) {
            abandon("could not be placed under the workload's resource limits");
            reap_locked(std::chrono::seconds(1));
            return false;
        }
        std::vector<std::uint8_t> payload;
        if (receive_frame(data_fd_, payload, options_.call_timeout, false) != Received::Ok) {
            abandon("did not start" + exit_description());
            reap_locked(std::chrono::seconds(1));
            return false;
        }
        return read_hello(wire::Reader(std::move(payload)));
    }

    bool read_hello(wire::Reader hello) {
        const bool loaded = hello.get<std::uint8_t>() != 0;
        const auto error = hello.text();
        if (!loaded) {
            logger_->log(LogLevel::error, "PluginIsolation", "cannot load " + plugin_.string() + ": " + error);
            reap_locked(std::chrono::seconds(1));
            return false;
        }
        // Keep the first copy: PluginWrapper holds pointers into it.
        const bool first = strings_.empty();
        std::vector<std::string> strings;
        for (int i = 0; i < 3; ++i) strings.push_back(hello.text());
        const auto abi = hello.get<std::int32_t>();
        const auto api = hello.get<std::int32_t>();
        for (int i = 0; i < 5; ++i) strings.push_back(hello.text());
        std::set<std::string> symbols;
        for (auto n = hello.get<std::uint64_t>(); n > 0 && hello.ok(); --n) symbols.insert(hello.text());
        if (!hello.ok()) return false;
        if (first) {
            strings_ = std::move(strings);
            symbols_ = std::move(symbols);
            manifest_ = {strings_[0].c_str(), strings_[1].c_str(), strings_[2].c_str(), abi, api,
                         strings_[3].c_str(), strings_[4].c_str(), strings_[5].c_str(), strings_[6].c_str(),
                         strings_[7].c_str()};
        }
        return true;
    }

    // Brings a replacement worker to where the old one was.
    bool replay_locked() {
        const auto step = [this](const Op op, const wire::Writer& args) {
            return exchange_locked(op, args, options_.call_timeout, false).status == 0;
        };
        wire::Writer none, config;
        config.str(configuration_.value_or(std::string{}));
        if (initialized_ && !step(Op::Initialize, none)) return false;
        if (configuration_ && !step(Op::Configure, config)) return false;
        if (acquired_ && !step(Op::Acquire, none)) return false;
        if (started_ && !step(Op::Start, none)) return false;
        logger_->log(LogLevel::info, "PluginIsolation", "plugin worker restarted: " + plugin_.filename().string());
        return true;
    }

    const std::filesystem::path plugin_;
    const IsolationOptions options_;
    const std::shared_ptr<Logger> logger_;
    std::mutex data_mutex_;
    std::mutex control_mutex_;
    int data_fd_{-1};
    int control_fd_{-1};
    std::atomic<pid_t> pid_{-1};
    std::atomic<bool> dead_{true};
    std::atomic<std::uint32_t> generation_{0};
    std::atomic<std::int64_t> interrupt_at_{0};
    std::mutex hook_mutex_;
    std::function<bool(pid_t)> spawn_hook_;
    bool initialized_{false};
    std::optional<std::string> configuration_;
    bool acquired_{false};
    bool started_{false};
    std::vector<std::string> strings_;
    std::set<std::string> symbols_;
    ARISEPluginManifest manifest_{};
};

}  // namespace
}  // namespace arise::wal

// The ABI's opaque handles, as the daemon sees an isolated plugin.
struct ARISEPluginHandle { arise::wal::Worker* worker; };
struct ARISEBackendHandle { arise::wal::Worker* worker; std::uint32_t id; std::uint32_t generation; };
struct ARISEModelHandle { std::uint32_t id; std::uint32_t generation; };

namespace arise::wal {
namespace {

thread_local Worker* constructing = nullptr;

// Arrays handed out through the ABI's free_* functions, which pass back only a
// pointer. Each owner keeps the strings the array points into.
std::mutex owned_mutex;
std::map<const void*, std::shared_ptr<void>> owned;

void keep(const void* key, std::shared_ptr<void> holder) {
    std::lock_guard lock(owned_mutex);
    owned[key] = std::move(holder);
}
void drop(const void* key) {
    std::lock_guard lock(owned_mutex);
    owned.erase(key);
}

int simple(ARISEPluginHandle* h, const Op op, const bool may_restart = true) {
    return h->worker->call(op, {}, h->worker->options().call_timeout, may_restart).status;
}

ARISEPluginHandle* p_create() { return constructing != nullptr ? new ARISEPluginHandle{constructing} : nullptr; }
void p_destroy(ARISEPluginHandle* h) {
    h->worker->quit();
    delete h;
}
int p_initialize(ARISEPluginHandle* h) {
    const int status = simple(h, Op::Initialize);
    if (status == 0) h->worker->remember_initialized();
    return status;
}
int p_configure(ARISEPluginHandle* h, const char* config) {
    wire::Writer args;
    args.str(config);
    const int status = h->worker->call(Op::Configure, args, h->worker->options().call_timeout, true).status;
    if (status == 0) h->worker->remember_configuration(config != nullptr ? config : "");
    return status;
}
int p_acquire(ARISEPluginHandle* h) {
    const int status = simple(h, Op::Acquire);
    if (status == 0) h->worker->remember_acquired(true);
    return status;
}
int p_start(ARISEPluginHandle* h) {
    const int status = simple(h, Op::Start);
    if (status == 0) h->worker->remember_started(true);
    return status;
}
int p_pause(ARISEPluginHandle* h) { return simple(h, Op::Pause); }
int p_resume(ARISEPluginHandle* h) { return simple(h, Op::Resume); }
// A worker that already died holds nothing, so stopping and releasing succeed.
int p_stop(ARISEPluginHandle* h) {
    h->worker->remember_started(false);
    const int status = simple(h, Op::Stop, false);
    return status == kWorkerRestarted || status == kWorkerCrashed ? 0 : status;
}
int p_release(ARISEPluginHandle* h) {
    const int status = simple(h, Op::Release, false);
    h->worker->forget_ownership();
    h->worker->quit();  // returns the plugin's memory and threads to the kernel
    return status == kWorkerRestarted || status == kWorkerCrashed ? 0 : status;
}
int p_shutdown(ARISEPluginHandle* h) {
    const int status = simple(h, Op::Shutdown, false);
    return status == kWorkerRestarted ? 0 : status;
}
int p_health(ARISEPluginHandle* h) {
    const auto reply = h->worker->control(Op::Health, {});
    return reply.delivered ? reply.status : 0;  // a dead worker is unhealthy
}

size_t p_get_metrics(ARISEPluginHandle* h, CMetricDef** out) {
    auto reply = h->worker->call(Op::Metrics, {}, h->worker->options().call_timeout, true);
    struct Holder { std::vector<CMetricDef> items; std::vector<std::string> text; };
    auto holder = std::make_shared<Holder>();
    const auto n = reply.delivered ? std::min<std::uint64_t>(reply.body.get<std::uint64_t>(), 1024) : 0;
    holder->text.reserve(n * 2);
    for (std::uint64_t i = 0; i < n; ++i) {
        holder->text.push_back(reply.body.text());
        const auto type = reply.body.get<std::int32_t>();
        holder->text.push_back(reply.body.text());
        holder->items.push_back({holder->text[2 * i].c_str(), type, holder->text[2 * i + 1].c_str()});
    }
    *out = holder->items.empty() ? nullptr : holder->items.data();
    if (*out != nullptr) keep(*out, holder);
    return n;
}
void p_free_metrics(CMetricDef* metrics) { drop(metrics); }

struct GraphHolder {
    CStateGraph graph{};
    std::vector<CStateNode> nodes;
    std::vector<std::vector<CStateTransition>> transitions;
    std::vector<std::unique_ptr<std::string>> text;
    const char* intern(std::string value) {
        text.push_back(std::make_unique<std::string>(std::move(value)));
        return text.back()->c_str();
    }
};

CStateGraph* p_get_graph(ARISEPluginHandle* h) {
    auto reply = h->worker->call(Op::Graph, {}, h->worker->options().call_timeout, true);
    if (!reply.delivered || reply.body.get<std::uint8_t>() == 0) return nullptr;
    auto holder = std::make_shared<GraphHolder>();
    const char* initial = holder->intern(reply.body.text());
    const auto n = std::min<std::uint64_t>(reply.body.get<std::uint64_t>(), 256);
    holder->transitions.reserve(n * 2);
    const auto read = [&]() -> std::pair<CStateTransition*, size_t> {
        const auto count = std::min<std::uint64_t>(reply.body.get<std::uint64_t>(), 256);
        auto& list = holder->transitions.emplace_back();
        for (std::uint64_t i = 0; i < count; ++i) {
            const char* target = holder->intern(reply.body.text());
            list.push_back({target, reply.body.get<std::int32_t>()});
        }
        return {list.data(), list.size()};
    };
    for (std::uint64_t i = 0; i < n; ++i) {
        const char* name = holder->intern(reply.body.text());
        const auto escalations = read();
        const auto recoveries = read();
        holder->nodes.push_back({name, escalations.first, escalations.second, recoveries.first, recoveries.second});
    }
    holder->graph = {initial, holder->nodes.data(), holder->nodes.size()};
    CStateGraph* graph = &holder->graph;
    keep(graph, holder);
    return graph;
}
void p_free_graph(CStateGraph* graph) { drop(graph); }

bool evaluate(const Op op, ARISEPluginHandle* h, const char* state, const char* target,
              const CTelemetryMetric* metrics, const size_t n) {
    wire::Writer args;
    args.str(state);
    args.str(target);
    args.put<std::uint64_t>(n);
    for (size_t i = 0; i < n; ++i) {
        args.str(metrics[i].key);
        args.put<double>(metrics[i].value);
    }
    const auto reply = h->worker->control(op, args);
    return reply.delivered && reply.status == 1;
}
bool p_eval_escalation(ARISEPluginHandle* h, const char* s, const char* t, const CTelemetryMetric* m, size_t n) {
    return evaluate(Op::Escalation, h, s, t, m, n);
}
bool p_eval_recovery(ARISEPluginHandle* h, const char* s, const char* t, const CTelemetryMetric* m, size_t n) {
    return evaluate(Op::Recovery, h, s, t, m, n);
}

struct ResourceHolder { CResourceProfile profile{}; std::vector<std::string> text; std::vector<const char*> units; };
CResourceProfile* p_get_resources(ARISEPluginHandle* h) {
    auto reply = h->worker->call(Op::Resources, {}, h->worker->options().call_timeout, true);
    if (!reply.delivered || reply.body.get<std::uint8_t>() == 0) return nullptr;
    auto holder = std::make_shared<ResourceHolder>();
    const auto memory = reply.body.get<std::uint64_t>();
    const auto storage = reply.body.get<std::uint64_t>();
    const auto n = std::min<std::uint64_t>(reply.body.get<std::uint64_t>(), 64);
    for (std::uint64_t i = 0; i < n; ++i) holder->text.push_back(reply.body.text());
    for (const auto& unit : holder->text) holder->units.push_back(unit.c_str());
    holder->profile = {memory, storage, holder->units.data(), holder->units.size()};
    CResourceProfile* profile = &holder->profile;
    keep(profile, holder);
    return profile;
}
void p_free_resources(CResourceProfile* profile) { drop(profile); }

void p_calibrate(ARISEPluginHandle* h, const char* model, size_t count, CCalibrationSample* out) {
    wire::Writer args;
    args.str(model);
    args.put<std::uint64_t>(count);
    auto reply = h->worker->call(Op::Calibrate, args, h->worker->options().load_timeout, true, true);
    const auto n = reply.delivered ? reply.body.get<std::uint64_t>() : 0;
    for (size_t i = 0; i < count; ++i) out[i].latency_ms = i < n ? reply.body.get<double>() : 0.0;
}

void p_execute_action(ARISEPluginHandle* h, const char* name, const CActionPayload* payload) {
    std::string first, second;
    float value = 0.0F;
    if (payload->type == ARISE_ACTION_MODEL_SWITCH) {
        first.assign(payload->data.model_switch.model_id, payload->data.model_switch.model_id_len);
    } else if (payload->type == ARISE_ACTION_RATE_CHANGE) {
        value = payload->data.rate_change.target_rate;
    } else if (payload->type == ARISE_ACTION_QUALITY_SCALE) {
        value = payload->data.quality_scale.scale;
    } else {
        first.assign(payload->data.generic_kv.key, payload->data.generic_kv.key_len);
        second.assign(payload->data.generic_kv.value, payload->data.generic_kv.value_len);
    }
    wire::Writer args;
    args.str(name);
    args.put<std::int32_t>(payload->type);
    args.str(first);
    args.str(second);
    args.put<float>(value);
    h->worker->control(Op::Action, args);
}

struct KeyHolder { std::vector<std::string> text; std::vector<const char*> keys; };
size_t p_get_telemetry_keys(ARISEPluginHandle* h, const char*** out) {
    auto reply = h->worker->call(Op::TelemetryKeys, {}, h->worker->options().call_timeout, true);
    auto holder = std::make_shared<KeyHolder>();
    const auto n = reply.delivered ? std::min<std::uint64_t>(reply.body.get<std::uint64_t>(), 1024) : 0;
    for (std::uint64_t i = 0; i < n; ++i) holder->text.push_back(reply.body.text());
    for (const auto& key : holder->text) holder->keys.push_back(key.c_str());
    *out = holder->keys.empty() ? nullptr : holder->keys.data();
    if (*out != nullptr) keep(*out, holder);
    return n;
}
void p_free_telemetry_keys(const char** keys) { drop(keys); }

struct HintHolder { std::vector<std::string> text; std::vector<CQoSHint> hints; };
size_t p_get_qos_hints(ARISEPluginHandle* h, CQoSHint** out) {
    auto reply = h->worker->call(Op::QosHints, {}, h->worker->options().call_timeout, true);
    auto holder = std::make_shared<HintHolder>();
    const auto n = reply.delivered ? std::min<std::uint64_t>(reply.body.get<std::uint64_t>(), 1024) : 0;
    for (std::uint64_t i = 0; i < n * 2; ++i) holder->text.push_back(reply.body.text());
    for (std::uint64_t i = 0; i < n; ++i) holder->hints.push_back({holder->text[2 * i].c_str(), holder->text[2 * i + 1].c_str()});
    *out = holder->hints.empty() ? nullptr : holder->hints.data();
    if (*out != nullptr) keep(*out, holder);
    return n;
}
void p_free_qos_hints(CQoSHint* hints) { drop(hints); }

ARISEBackendHandle* p_create_backend(ARISEPluginHandle* h, const char* name) {
    wire::Writer args;
    args.str(name);
    auto reply = h->worker->call(Op::CreateBackend, args, h->worker->options().load_timeout, true);
    if (!reply.delivered || reply.status != 0) return nullptr;
    const auto id = reply.body.get<std::uint32_t>();
    return new ARISEBackendHandle{h->worker, id, h->worker->generation()};
}
void p_destroy_backend(ARISEBackendHandle* backend) {
    if (backend->generation == backend->worker->generation()) {
        wire::Writer args;
        args.put<std::uint32_t>(backend->id);
        backend->worker->call(Op::DestroyBackend, args, backend->worker->options().call_timeout, false);
    }
    delete backend;
}
ARISEModelHandle* p_load_model(ARISEBackendHandle* backend, const char* id, const char* path) {
    if (backend->generation != backend->worker->generation()) return nullptr;
    wire::Writer args;
    args.put<std::uint32_t>(backend->id);
    args.str(id);
    args.str(path);
    auto reply = backend->worker->call(Op::Load, args, backend->worker->options().load_timeout, false, true);
    if (!reply.delivered || reply.status != 0) return nullptr;
    return new ARISEModelHandle{reply.body.get<std::uint32_t>(), backend->generation};
}
void p_unload_model(ARISEBackendHandle* backend, ARISEModelHandle* model) {
    if (model->generation == backend->worker->generation()) {
        wire::Writer args;
        args.put<std::uint32_t>(backend->id);
        args.put<std::uint32_t>(model->id);
        backend->worker->call(Op::Unload, args, backend->worker->options().call_timeout, false);
    }
    delete model;
}
size_t p_output_count(ARISEBackendHandle* backend, ARISEModelHandle* model) {
    wire::Writer args;
    args.put<std::uint32_t>(backend->id);
    args.put<std::uint32_t>(model->id);
    // With a dead or replaced worker, report one output so that infer() is
    // reached and returns the reason.
    if (model->generation != backend->worker->generation() || backend->worker->pid() < 0) return 1;
    auto reply = backend->worker->call(Op::OutputCount, args, backend->worker->options().call_timeout, false);
    return reply.delivered && reply.status == 0 ? reply.body.get<std::uint64_t>() : 1;
}

void write_tensor(wire::Writer& args, const CTensor& t) {
    args.str(t.name);
    args.put<std::uint64_t>(t.shape == nullptr ? 0 : t.num_dims);
    for (size_t i = 0; t.shape != nullptr && i < t.num_dims; ++i) args.put<std::int64_t>(t.shape[i]);
    args.put<std::int32_t>(t.data_type);
    args.put<std::uint8_t>(t.data != nullptr);
    if (t.data != nullptr) args.bytes(t.data, t.data_size);
}

int p_infer(ARISEBackendHandle* backend, ARISEModelHandle* model, const CTensor* inputs, size_t num_inputs,
            CTensor* outputs, size_t num_outputs) {
    if (model->generation != backend->worker->generation()) return kWorkerRestarted;
    wire::Writer args;
    args.put<std::uint32_t>(backend->id);
    args.put<std::uint32_t>(model->id);
    args.put<std::uint64_t>(num_inputs);
    for (size_t i = 0; i < num_inputs; ++i) write_tensor(args, inputs[i]);
    args.put<std::uint64_t>(num_outputs);
    for (size_t i = 0; i < num_outputs; ++i) write_tensor(args, outputs[i]);
    auto reply = backend->worker->call(Op::Infer, args, backend->worker->options().inference_timeout, false, true);
    if (!reply.delivered || reply.status != 0) return reply.status;

    // Names and shapes must outlive this call; the wrapper copies them next.
    thread_local std::vector<std::string> names;
    thread_local std::vector<std::vector<std::int64_t>> shapes;
    const auto n = std::min<std::uint64_t>(reply.body.get<std::uint64_t>(), num_outputs);
    names.assign(n, {});
    shapes.assign(n, {});
    for (std::uint64_t i = 0; i < n; ++i) {
        const auto name = reply.body.str();
        if (name) names[i] = *name;
        shapes[i].resize(std::min<std::uint64_t>(reply.body.get<std::uint64_t>(), 16));
        for (auto& dim : shapes[i]) dim = reply.body.get<std::int64_t>();
        outputs[i].data_type = reply.body.get<std::int32_t>();
        outputs[i].name = name ? names[i].c_str() : nullptr;
        outputs[i].shape = shapes[i].empty() ? nullptr : shapes[i].data();
        outputs[i].num_dims = shapes[i].size();
        if (reply.body.get<std::uint8_t>() == 0) continue;
        const auto data = reply.body.bytes();
        // Reuse the caller's buffer when it fits, else allocate one that the
        // wrapper releases through free_output.
        if (outputs[i].data == nullptr || data.size() > outputs[i].data_size) {
            outputs[i].data = std::malloc(std::max<std::size_t>(data.size(), 1));
            if (outputs[i].data == nullptr) return -1;
        }
        if (!data.empty()) std::memcpy(outputs[i].data, data.data(), data.size());
        outputs[i].data_size = data.size();
    }
    return reply.body.ok() ? 0 : -1;
}
void p_free_output(void* data) { std::free(data); }

int p_create_inputs(ARISEPluginHandle* h, const char* model, CWorkloadInputs* out) {
    wire::Writer args;
    args.str(model);
    auto reply = h->worker->call(Op::Inputs, args, h->worker->options().inference_timeout, true, true);
    out->tensors = nullptr;
    out->num_tensors = 0;
    if (!reply.delivered) return reply.status;
    const auto n = std::min<std::uint64_t>(reply.body.get<std::uint64_t>(), 32);
    if (n == 0) return reply.status;
    auto* tensors = new CTensor[n]{};
    for (std::uint64_t i = 0; i < n; ++i) {
        const auto name = reply.body.str();
        const auto dims = std::min<std::uint64_t>(reply.body.get<std::uint64_t>(), 16);
        auto* shape = dims != 0 ? new std::int64_t[dims] : nullptr;
        for (std::uint64_t d = 0; d < dims; ++d) shape[d] = reply.body.get<std::int64_t>();
        const auto type = reply.body.get<std::int32_t>();
        std::uint8_t* data = nullptr;
        std::size_t size = 0;
        if (reply.body.get<std::uint8_t>() != 0) {
            const auto raw = reply.body.bytes();
            size = raw.size();
            data = new std::uint8_t[std::max<std::size_t>(size, 1)];
            if (size != 0) std::memcpy(data, raw.data(), size);
        }
        tensors[i] = {name ? ::strdup(name->c_str()) : nullptr, shape, dims, type, data, size};
    }
    out->tensors = tensors;
    out->num_tensors = n;
    return reply.status;
}
void p_free_inputs(CWorkloadInputs* inputs) {
    for (size_t i = 0; i < inputs->num_tensors; ++i) {
        std::free(const_cast<char*>(inputs->tensors[i].name));
        delete[] inputs->tensors[i].shape;
        delete[] static_cast<std::uint8_t*>(inputs->tensors[i].data);
    }
    delete[] inputs->tensors;
    inputs->tensors = nullptr;
    inputs->num_tensors = 0;
}

void* proxy_for(const Worker& worker, const std::string& name) {
    static const std::map<std::string, void*> proxies{
#define P(symbol, function) {symbol, reinterpret_cast<void*>(&function)}
        P("create", p_create), P("destroy", p_destroy), P("initialize", p_initialize), P("configure", p_configure),
        P("start", p_start), P("pause", p_pause), P("resume", p_resume), P("stop", p_stop), P("shutdown", p_shutdown),
        P("acquire", p_acquire), P("release", p_release), P("health_check", p_health),
        P("get_metrics", p_get_metrics), P("free_metrics", p_free_metrics), P("get_graph", p_get_graph),
        P("free_graph", p_free_graph), P("eval_escalation", p_eval_escalation), P("eval_recovery", p_eval_recovery),
        P("get_resources", p_get_resources), P("free_resources", p_free_resources),
        P("run_calibration_harness", p_calibrate), P("execute_action", p_execute_action),
        P("get_telemetry_keys", p_get_telemetry_keys), P("free_telemetry_keys", p_free_telemetry_keys),
        P("get_default_qos_hints", p_get_qos_hints), P("free_qos_hints", p_free_qos_hints),
        P("create_backend", p_create_backend), P("destroy_backend", p_destroy_backend),
        P("backend_load_model", p_load_model), P("backend_unload_model", p_unload_model),
        P("backend_infer", p_infer), P("backend_get_output_count", p_output_count), P("free_output", p_free_output),
        P("create_workload_inputs", p_create_inputs), P("free_workload_inputs", p_free_inputs)
#undef P
    };
    const std::string prefix = "arise_plugin_";
    const std::string key = name.substr(prefix.size());
    // The ownership hooks are always bound: releasing is what ends the worker.
    if (key != "create" && key != "destroy" && key != "acquire" && key != "release" && !worker.has(key)) return nullptr;
    const auto found = proxies.find(key);
    return found == proxies.end() ? nullptr : found->second;
}

}  // namespace

std::string default_plugin_host_path() {
    if (const char* env = std::getenv("ARISE_PLUGIN_HOST"); env != nullptr && *env != '\0') return env;
    std::error_code error;
    const auto self = std::filesystem::read_symlink("/proc/self/exe", error);
    return (error ? std::filesystem::path(".") : self.parent_path()) / "arise-plugin-host";
}

std::shared_ptr<PluginWrapper> make_isolated_plugin(const std::filesystem::path& path, const IsolationOptions& options,
                                                    std::shared_ptr<Logger> logger) {
    auto worker = std::make_shared<Worker>(path, options, logger);
    if (!worker->launch()) return nullptr;
    constructing = worker.get();
    const auto* const raw = worker.get();
    std::shared_ptr<PluginWrapper> wrapper;
    try {
        wrapper = std::make_shared<PluginWrapper>(
            worker, raw->manifest(), logger,
            [raw](const char* symbol) { return proxy_for(*raw, symbol); });
    } catch (const std::exception& e) {
        constructing = nullptr;
        logger->log(LogLevel::error, "PluginIsolation", path.filename().string() + ": " + e.what());
        return nullptr;
    }
    constructing = nullptr;
    wrapper->set_worker(worker);
    // Discovery only needed the manifest. The selected plugin's worker is
    // started again by its first lifecycle call; the others never run.
    worker->quit();
    return wrapper;
}

}  // namespace arise::wal
