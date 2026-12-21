// arise-plugin-host: runs one workload plugin in its own process so that a
// crash, hang or leak inside it cannot take the daemon down. Started only by
// arised, with two sockets already open: fd 3 (lifecycle and inference) and
// fd 4 (probes and actions, which must work while an inference is running).
#include "arise/wal/plugin_abi.h"
#include "isolation_wire.hpp"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <map>
#include <thread>
#include <unistd.h>

namespace wire = arise::wal::wire;
using wire::Op;

namespace {

void* library = nullptr;
ARISEPluginHandle* instance = nullptr;
std::map<std::uint32_t, ARISEBackendHandle*> backends;
std::map<std::uint32_t, ARISEModelHandle*> models;
std::uint32_t next_id = 1;

template <typename F> F symbol(const char* name) {
    return reinterpret_cast<F>(::dlsym(library, (std::string("arise_plugin_") + name).c_str()));
}
#define FN(name) symbol<decltype(&arise_plugin_##name)>(#name)

const char* const kSymbols[] = {
    "create", "destroy", "initialize", "configure", "start", "pause", "resume", "stop", "shutdown",
    "acquire", "release", "health_check", "get_metrics", "free_metrics", "get_graph", "free_graph",
    "eval_escalation", "eval_recovery", "get_resources", "free_resources", "run_calibration_harness",
    "execute_action", "get_telemetry_keys", "free_telemetry_keys", "get_default_qos_hints",
    "free_qos_hints", "create_backend", "destroy_backend", "backend_load_model",
    "backend_unload_model", "backend_infer", "backend_get_output_count", "free_output",
    "create_workload_inputs", "free_workload_inputs"};

template <typename F> std::int32_t lifecycle(F fn, const std::int32_t absent) {
    return fn == nullptr ? absent : fn(instance);
}

void put_tensor(wire::Writer& out, const CTensor& tensor) {
    out.str(tensor.name);
    out.put<std::uint64_t>(tensor.shape == nullptr ? 0 : tensor.num_dims);
    for (std::size_t i = 0; tensor.shape != nullptr && i < tensor.num_dims; ++i) out.put<std::int64_t>(tensor.shape[i]);
    out.put<std::int32_t>(tensor.data_type);
    out.put<std::uint8_t>(tensor.data != nullptr);
    if (tensor.data != nullptr) out.bytes(tensor.data, tensor.data_size);
}

struct OwnedTensor {
    std::optional<std::string> name;
    std::vector<std::int64_t> shape;
    std::vector<std::uint8_t> data;
    bool has_data{false};
    CTensor view{};
};

std::vector<OwnedTensor> read_tensors(wire::Reader& in) {
    std::vector<OwnedTensor> tensors(std::min<std::uint64_t>(in.get<std::uint64_t>(), 64));
    for (auto& t : tensors) {
        t.name = in.str();
        t.shape.resize(std::min<std::uint64_t>(in.get<std::uint64_t>(), 16));
        for (auto& dim : t.shape) dim = in.get<std::int64_t>();
        const auto type = in.get<std::int32_t>();
        t.has_data = in.get<std::uint8_t>() != 0;
        if (t.has_data) t.data = in.bytes();
        t.view = {t.name ? t.name->c_str() : nullptr, t.shape.empty() ? nullptr : t.shape.data(), t.shape.size(),
                  type, t.has_data ? t.data.data() : nullptr, t.data.size()};
    }
    return tensors;
}

std::int32_t infer(wire::Reader& in, wire::Writer& out) {
    const auto backend = backends.find(in.get<std::uint32_t>());
    const auto model = models.find(in.get<std::uint32_t>());
    auto inputs = read_tensors(in);
    auto outputs = read_tensors(in);
    const auto fn = FN(backend_infer);
    if (fn == nullptr || backend == backends.end() || model == models.end() || !in.ok()) return -1;
    std::vector<CTensor> c_inputs, c_outputs;
    for (auto& t : inputs) c_inputs.push_back(t.view);
    for (auto& t : outputs) c_outputs.push_back(t.view);
    const std::int32_t status = fn(backend->second, model->second, c_inputs.data(), c_inputs.size(),
                                   c_outputs.data(), c_outputs.size());
    out.put<std::uint64_t>(status == 0 ? c_outputs.size() : 0);
    if (status != 0) return status;
    for (std::size_t i = 0; i < c_outputs.size(); ++i) {
        put_tensor(out, c_outputs[i]);
        // A buffer the plugin allocated is ours to free once it is serialised.
        if (c_outputs[i].data != nullptr && c_outputs[i].data != outputs[i].view.data) {
            if (const auto release = FN(free_output)) release(c_outputs[i].data);
            else std::free(c_outputs[i].data);
        }
    }
    return 0;
}

std::int32_t evaluate(const Op op, wire::Reader& in) {
    const auto state = in.text();
    const auto target = in.text();
    const auto count = std::min<std::uint64_t>(in.get<std::uint64_t>(), 256);
    std::vector<std::string> keys(count);
    std::vector<CTelemetryMetric> metrics(count);
    for (std::size_t i = 0; i < count; ++i) {
        keys[i] = in.text();
        metrics[i] = {keys[i].c_str(), in.get<double>()};
    }
    const auto fn = op == Op::Escalation ? FN(eval_escalation) : FN(eval_recovery);
    return fn != nullptr && fn(instance, state.c_str(), target.c_str(), metrics.data(), metrics.size()) ? 1 : 0;
}

void graph(wire::Writer& out) {
    const auto get = FN(get_graph);
    CStateGraph* g = get != nullptr ? get(instance) : nullptr;
    out.put<std::uint8_t>(g != nullptr);
    if (g == nullptr) return;
    out.str(g->initial_state);
    out.put<std::uint64_t>(g->num_nodes);
    const auto transitions = [&out](const CStateTransition* list, const std::size_t n) {
        out.put<std::uint64_t>(n);
        for (std::size_t i = 0; i < n; ++i) {
            out.str(list[i].target_state);
            out.put<std::int32_t>(list[i].dwell_time_s);
        }
    };
    for (std::size_t i = 0; i < g->num_nodes; ++i) {
        out.str(g->nodes[i].name);
        transitions(g->nodes[i].escalations, g->nodes[i].num_escalations);
        transitions(g->nodes[i].recoveries, g->nodes[i].num_recoveries);
    }
    if (const auto release = FN(free_graph)) release(g);
}

void action(wire::Reader& in) {
    const auto name = in.text();
    const auto type = static_cast<CActionType>(in.get<std::int32_t>());
    const auto first = in.text();
    const auto second = in.text();
    const auto value = in.get<float>();
    CActionPayload payload{};
    payload.type = type;
    if (type == ARISE_ACTION_MODEL_SWITCH) payload.data.model_switch = {first.c_str(), first.size()};
    else if (type == ARISE_ACTION_RATE_CHANGE) payload.data.rate_change.target_rate = value;
    else if (type == ARISE_ACTION_QUALITY_SCALE) payload.data.quality_scale.scale = value;
    else payload.data.generic_kv = {first.c_str(), first.size(), second.c_str(), second.size()};
    if (const auto fn = FN(execute_action)) fn(instance, name.c_str(), &payload);
}

std::int32_t handle(const Op op, wire::Reader& in, wire::Writer& out) {
    switch (op) {
        case Op::Initialize: return lifecycle(FN(initialize), -1);
        case Op::Configure: {
            const auto config = in.text();
            const auto fn = FN(configure);
            return fn == nullptr ? 0 : fn(instance, config.c_str());
        }
        case Op::Acquire: return lifecycle(FN(acquire), 0);
        case Op::Release: return lifecycle(FN(release), 0);
        case Op::Start: return lifecycle(FN(start), -1);
        case Op::Pause: return lifecycle(FN(pause), -1);
        case Op::Resume: return lifecycle(FN(resume), -1);
        case Op::Stop: return lifecycle(FN(stop), -1);
        case Op::Shutdown: return lifecycle(FN(shutdown), -1);
        case Op::Health: return lifecycle(FN(health_check), -1);
        case Op::Escalation:
        case Op::Recovery: return evaluate(op, in);
        case Op::Graph: graph(out); return 0;
        case Op::Action: action(in); return 0;
        case Op::Metrics: {
            const auto get = FN(get_metrics);
            CMetricDef* list = nullptr;
            const std::size_t n = get != nullptr ? get(instance, &list) : 0;
            out.put<std::uint64_t>(n);
            for (std::size_t i = 0; i < n; ++i) {
                out.str(list[i].name);
                out.put<std::int32_t>(list[i].type);
                out.str(list[i].unit);
            }
            if (const auto release = FN(free_metrics); release != nullptr && list != nullptr) release(list);
            return 0;
        }
        case Op::Resources: {
            const auto get = FN(get_resources);
            CResourceProfile* profile = get != nullptr ? get(instance) : nullptr;
            out.put<std::uint8_t>(profile != nullptr);
            if (profile == nullptr) return 0;
            out.put<std::uint64_t>(profile->expected_memory_bytes);
            out.put<std::uint64_t>(profile->expected_storage_bytes);
            out.put<std::uint64_t>(profile->num_compute_units);
            for (std::size_t i = 0; i < profile->num_compute_units; ++i) out.str(profile->compute_units[i]);
            if (const auto release = FN(free_resources)) release(profile);
            return 0;
        }
        case Op::TelemetryKeys: {
            const auto get = FN(get_telemetry_keys);
            const char** keys = nullptr;
            const std::size_t n = get != nullptr ? get(instance, &keys) : 0;
            out.put<std::uint64_t>(n);
            for (std::size_t i = 0; i < n; ++i) out.str(keys[i]);
            if (const auto release = FN(free_telemetry_keys); release != nullptr && keys != nullptr) release(keys);
            return 0;
        }
        case Op::QosHints: {
            const auto get = symbol<decltype(&arise_plugin_get_default_qos_hints)>("get_default_qos_hints");
            CQoSHint* hints = nullptr;
            const std::size_t n = get != nullptr ? get(instance, &hints) : 0;
            out.put<std::uint64_t>(n);
            for (std::size_t i = 0; i < n; ++i) {
                out.str(hints[i].key);
                out.str(hints[i].value);
            }
            if (const auto release = FN(free_qos_hints); release != nullptr && hints != nullptr) release(hints);
            return 0;
        }
        case Op::Calibrate: {
            const auto id = in.text();
            const auto n = std::min<std::uint64_t>(in.get<std::uint64_t>(), 100000);
            std::vector<CCalibrationSample> samples(n);
            if (const auto fn = FN(run_calibration_harness)) fn(instance, id.c_str(), n, samples.data());
            out.put<std::uint64_t>(n);
            for (const auto& s : samples) out.put<double>(s.latency_ms);
            return 0;
        }
        case Op::CreateBackend: {
            const auto name = in.text();
            const auto fn = FN(create_backend);
            ARISEBackendHandle* backend = fn != nullptr ? fn(instance, name.c_str()) : nullptr;
            if (backend == nullptr) return -1;
            backends[next_id] = backend;
            out.put<std::uint32_t>(next_id++);
            return 0;
        }
        case Op::DestroyBackend: {
            const auto it = backends.find(in.get<std::uint32_t>());
            if (it == backends.end()) return -1;
            if (const auto fn = FN(destroy_backend)) fn(it->second);
            backends.erase(it);
            return 0;
        }
        case Op::Load: {
            const auto backend = backends.find(in.get<std::uint32_t>());
            const auto id = in.text();
            const auto path = in.text();
            const auto fn = symbol<decltype(&arise_plugin_backend_load_model)>("backend_load_model");
            if (fn == nullptr || backend == backends.end()) return -1;
            ARISEModelHandle* model = fn(backend->second, id.c_str(), path.c_str());
            if (model == nullptr) return -1;
            models[next_id] = model;
            out.put<std::uint32_t>(next_id++);
            return 0;
        }
        case Op::Unload: {
            const auto backend = backends.find(in.get<std::uint32_t>());
            const auto model = models.find(in.get<std::uint32_t>());
            if (backend == backends.end() || model == models.end()) return -1;
            const auto fn = symbol<decltype(&arise_plugin_backend_unload_model)>("backend_unload_model");
            if (fn != nullptr) fn(backend->second, model->second);
            models.erase(model);
            return 0;
        }
        case Op::OutputCount: {
            const auto backend = backends.find(in.get<std::uint32_t>());
            const auto model = models.find(in.get<std::uint32_t>());
            const auto fn = symbol<decltype(&arise_plugin_backend_get_output_count)>("backend_get_output_count");
            if (fn == nullptr || backend == backends.end() || model == models.end()) return -1;
            out.put<std::uint64_t>(fn(backend->second, model->second));
            return 0;
        }
        case Op::Infer: return infer(in, out);
        case Op::Inputs: {
            const auto id = in.text();
            const auto make = FN(create_workload_inputs);
            const auto release = FN(free_workload_inputs);
            if (make == nullptr || release == nullptr) return -1;
            CWorkloadInputs inputs{};
            const std::int32_t status = make(instance, id.c_str(), &inputs);
            const bool usable = status == 0 && inputs.tensors != nullptr && inputs.num_tensors <= 32;
            out.put<std::uint64_t>(usable ? inputs.num_tensors : 0);
            for (std::size_t i = 0; usable && i < inputs.num_tensors; ++i) put_tensor(out, inputs.tensors[i]);
            release(&inputs);
            return status;
        }
        case Op::Quit: return 0;
    }
    return -1;
}

// Returns when the daemon closes the socket or asks us to quit.
void serve(const int fd) {
    for (;;) {
        std::uint32_t size = 0;
        const auto read_all = [fd](void* target, std::size_t n) {
            auto* at = static_cast<std::uint8_t*>(target);
            while (n != 0) {
                const auto got = ::recv(fd, at, n, 0);
                if (got < 0 && errno == EINTR) continue;
                if (got <= 0) return false;
                at += got;
                n -= static_cast<std::size_t>(got);
            }
            return true;
        };
        if (!read_all(&size, sizeof size) || size == 0 || size > wire::kMaxFrame) return;
        std::vector<std::uint8_t> payload(size);
        if (!read_all(payload.data(), size)) return;
        wire::Reader in(std::move(payload));
        const auto op = static_cast<Op>(in.get<std::uint8_t>());
        wire::Writer body;
        std::int32_t status = -1;
        try {
            status = handle(op, in, body);
        } catch (const std::exception& e) {
            std::fprintf(stderr, "[arise-plugin-host] plugin threw: %s\n", e.what());
        } catch (...) {
            std::fprintf(stderr, "[arise-plugin-host] plugin threw an unknown exception\n");
        }
        wire::Writer reply;
        reply.put<std::int32_t>(status);
        auto frame = reply.data();
        frame.insert(frame.end(), body.data().begin(), body.data().end());
        if (!wire::send_frame(fd, frame) || op == Op::Quit) return;
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "arise-plugin-host is started by arised; usage: arise-plugin-host PLUGIN.so\n");
        return 2;
    }
    // The daemon owns the lifecycle. Signals sent to the whole service (stop,
    // activate, release) must not kill the worker under it; it exits when its
    // sockets close.
    for (const int sig : {SIGINT, SIGTERM, SIGQUIT, SIGUSR1, SIGUSR2, SIGHUP, SIGPIPE}) std::signal(sig, SIG_IGN);

    library = ::dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    const ARISEPluginManifest* manifest = nullptr;
    std::string error;
    if (library == nullptr) {
        error = ::dlerror();
    } else if (const auto fn = FN(manifest)) {
        manifest = fn();
    }
    if (manifest != nullptr && (manifest->plugin_api_version != ARISE_PLUGIN_API_VERSION ||
                                manifest->plugin_abi_version != ARISE_PLUGIN_ABI_VERSION)) {
        error = "plugin API or ABI version mismatch";
    } else if (manifest != nullptr) {
        const auto create = FN(create);
        instance = create != nullptr ? create() : nullptr;
        if (instance == nullptr) error = "plugin failed to create an instance";
    } else if (error.empty()) {
        error = "plugin has no manifest";
    }

    wire::Writer hello;
    hello.put<std::uint8_t>(instance != nullptr);
    hello.str(error);
    if (instance != nullptr) {
        for (const char* text : {manifest->plugin_name, manifest->plugin_uuid, manifest->plugin_version}) hello.str(text);
        hello.put<std::int32_t>(manifest->plugin_abi_version);
        hello.put<std::int32_t>(manifest->plugin_api_version);
        for (const char* text : {manifest->supported_workload_type, manifest->supported_backends,
                                 manifest->capabilities, manifest->min_arise_version, manifest->author}) hello.str(text);
        std::vector<std::string> present;
        for (const char* name : kSymbols) {
            if (symbol<void*>(name) != nullptr) present.emplace_back(name);
        }
        hello.put<std::uint64_t>(present.size());
        for (const auto& name : present) hello.str(name);
    }
    if (!wire::send_frame(wire::kDataFd, hello.data()) || instance == nullptr) return 1;

    // Probes and actions are served beside the inference thread. If the daemon
    // goes away this thread notices even while an inference is stuck.
    std::thread([] {
        serve(wire::kControlFd);
        ::_exit(0);
    }).detach();
    serve(wire::kDataFd);

    if (const auto destroy = FN(destroy)) destroy(instance);
    std::fflush(nullptr);
    // Skip static destructors: the process is ending and a plugin's teardown
    // must not be able to hang it.
    ::_exit(0);
}
