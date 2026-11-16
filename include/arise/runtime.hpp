#pragma once

#include "arise/backend/backend_interface.hpp"
#include "arise/backend/backend_registry.hpp"
#include "arise/backend/workload_input.hpp"
#include "arise/contract.hpp"
#include "arise/fsm.hpp"
#include "arise/hardware/accelerator_inventory.hpp"
#include "arise/telemetry.hpp"

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace arise {

enum class Status { Ok, Error, ContractInfeasible, ThermalShutdown, NotInitialized, AlreadyRunning };

enum class EventType { StateChange, ContractViolation, ThermalWarning, Emergency, Shutdown };

struct QoSStatus {
    FSMState current_state{FSMState::NOMINAL};
    double current_rate_hz{0.0}; // 0 means not admission-limited.
    double current_latency_p99_ms{0.0};
    double current_power_w{0.0};
    double current_temp_c{0.0};
    double predicted_temp_c{0.0};
    double current_quality_score{0.0};
    uint64_t inference_count{0};
    uint64_t violation_count{0};
    uint64_t throttle_events_prevented{0};
    uint64_t callback_overflow_count{0};
    bool telemetry_healthy{false};
    bool calibration_complete{false};
    bool contract_compliant{false};
    std::string active_model_id;
    std::string active_backend;
    std::string last_error;
};

using Callback = std::function<void(const QoSStatus&)>;
using CalibrationInputProvider = backend::WorkloadInputProvider;

// Dependencies make the generic runtime testable and embeddable without
// putting any workload data, model formats, or device-specific behavior in
// Runtime. The production default discovers Linux sensors and registers only
// the compiled, verified ONNX CPU backend.
struct RuntimeDependencies {
    std::shared_ptr<backend::BackendRegistry> backend_registry;
    std::unique_ptr<ISensorProvider> sensor_provider;
    CalibrationInputProvider calibration_input_provider;
    std::shared_ptr<Logger> logger;
};

class Runtime final {
public:
    Runtime();
    explicit Runtime(RuntimeDependencies dependencies);
    ~Runtime();

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    Status Initialize(const std::string& contract_path);
    // Blocks on the caller's thread until Stop(), mirroring the published API.
    Status Start();
    Status Stop();
    Status GetStatus(QoSStatus* status) const;
    Status RegisterCallback(EventType event, Callback callback);
    Status Recalibrate();
    Status GetCalibrationReport(std::string* json_report) const;

    // Generic asynchronous workload entry points. Input construction remains
    // with the workload owner; Runtime only provides admission and lifecycle
    // orchestration over the selected preloaded model/backend.
    Result<uint64_t> Submit(std::vector<backend::Tensor> inputs, int priority = 0,
                            backend::StreamCallback stream_callback = nullptr);
    Result<backend::InferenceResult> Wait(uint64_t runtime_request_id,
                                          std::chrono::milliseconds timeout = std::chrono::milliseconds::max());
    Result<void> Cancel(uint64_t runtime_request_id);

    [[nodiscard]] std::string LastError() const;
    [[nodiscard]] std::vector<backend::RegisteredBackend> RegisteredBackends() const;
    [[nodiscard]] std::vector<hardware::AcceleratorInfo> DiscoverAccelerators() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace arise
