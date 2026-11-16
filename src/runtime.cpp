#include "arise/runtime.hpp"

#include "arise/backend/onnx_engine.hpp"
#ifdef HAS_WHISPER
#include "arise/backend/whisper_engine.hpp"
#endif
#ifdef HAS_ESPEAK
#include "arise/backend/espeak_engine.hpp"
#endif
#include "arise/backend/model_resolver.hpp"
#include "arise/calibration.hpp"
#include "arise/linux_sensor_provider.hpp"
#include "arise/thermal_predictor.hpp"
#include "arise/workload_lifecycle.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <iomanip>
#include <limits>
#include <map>
#include <mutex>
#include <numeric>
#include <optional>
#include <set>
#include <shared_mutex>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <utility>

namespace arise {
namespace {

constexpr size_t kCallbackQueueLimit = 256;
constexpr std::chrono::seconds kCalibrationInferenceTimeout{30};

bool is_terminal(const backend::InferenceStatus status) {
    return status == backend::InferenceStatus::Completed || status == backend::InferenceStatus::Failed ||
           status == backend::InferenceStatus::Cancelled || status == backend::InferenceStatus::Timeout;
}

double percentile(std::vector<double> values, double quantile) {
    if (values.empty()) return std::numeric_limits<double>::quiet_NaN();
    std::sort(values.begin(), values.end());
    const double scaled_index = quantile * static_cast<double>(values.size() - 1);
    const size_t lower = static_cast<size_t>(std::floor(scaled_index));
    const size_t upper = static_cast<size_t>(std::ceil(scaled_index));
    const double fraction = scaled_index - static_cast<double>(lower);
    return values[lower] + fraction * (values[upper] - values[lower]);
}

std::string json_escape(const std::string& value) {
    std::string escaped;
    escaped.reserve(value.size());
    for (const char character : value) {
        if (character == '"' || character == '\\') escaped.push_back('\\');
        escaped.push_back(character);
    }
    return escaped;
}

void append_json_number(std::ostringstream& json, const double value) {
    if (std::isfinite(value)) {
        json << value;
    } else {
        json << "null";
    }
}

} // namespace

class Runtime::Impl final {
private:
    struct ArmedModel {
        ModelSpec spec;
        backend::BackendSelection selection;
        std::string resolved_path;
    };
    struct ModelBinding {
        ModelSpec spec;
        std::shared_ptr<backend::IBackendEngine> engine;
        std::unique_ptr<backend::IModelHandle> handle;
        backend::BackendSelection selection;
    };
    struct RequestBinding {
        std::shared_ptr<backend::IBackendEngine> engine;
        uint64_t backend_request_id{0};
    };
    struct CallbackEvent {
        EventType type;
        QoSStatus status;
    };

public:
    explicit Impl(RuntimeDependencies dependencies)
        : registry_(dependencies.backend_registry ? std::move(dependencies.backend_registry) : std::make_shared<backend::BackendRegistry>()),
          sensors_(dependencies.sensor_provider ? std::move(dependencies.sensor_provider) : std::make_unique<LinuxSensorProvider>()),
          calibration_input_provider_(std::move(dependencies.calibration_input_provider)),
          logger_(dependencies.logger ? std::move(dependencies.logger) : std::make_shared<Logger>(LogLevel::info)) {
        register_builtin_backends();
        callback_thread_ = std::jthread([this](std::stop_token token) { callback_loop(token); });
    }

    ~Impl() {
        stop();
        {
            std::lock_guard<std::mutex> lock(callback_mutex_);
            callback_stopping_ = true;
        }
        callback_cv_.notify_all();
    }

    Status initialize(const std::string& contract_path) {
        std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
        if (running_.load(std::memory_order_acquire)) return Status::AlreadyRunning;
        {
            std::lock_guard<std::mutex> request_lock(requests_mutex_);
            if (!requests_.empty()) {
                return fail(Status::Error, "runtime cannot be reinitialized while inference requests are outstanding");
            }
        }
        clear_error();
        try {
            QoSContract parsed = ContractParser::parse(contract_path);
            // Initialize is the passive ARMED transition: validate the exact
            // backend registrations and model locations, but do not construct
            // a backend or load any model weights. Those side effects belong
            // to explicit Start()/Recalibrate() activation only.
            std::unordered_map<std::string, ArmedModel> armed_models;
            const auto registrations = registry_->registrations();
            for (const auto& model : parsed.models) {
                auto selection = backend::parse_backend_selection(model.backend);
                if (!selection) return fail(Status::Error, selection.error().what());
                const auto registration = std::find_if(registrations.begin(), registrations.end(), [&](const backend::RegisteredBackend& item) {
                    return item.backend_name == selection.value().backend_name && item.target == selection.value().target;
                });
                if (registration == registrations.end()) {
                    return fail(Status::Error, "no verified backend factory registered for " + selection.value().backend_name + "@" +
                                                   backend::to_string(selection.value().target));
                }
                const auto resolved_path = backend::resolve_model_file(model.id, model.path);
                if (!resolved_path) return fail(Status::Error, resolved_path.error().what());
                if (!armed_models.emplace(model.id, ArmedModel{model, selection.value(), resolved_path.value()}).second) {
                    return fail(Status::Error, "contract contains duplicate model ID: " + model.id);
                }
            }
            if (armed_models.empty()) return fail(Status::Error, "contract did not declare any models to arm");
            const auto initial = armed_models.find(parsed.model_degradation_order.front());
            if (initial == armed_models.end()) return fail(Status::Error, "initial model is missing after arming");
            const std::string initial_model_id = initial->first;
            {
                std::unique_lock<std::shared_mutex> lock(state_mutex_);
                contract_ = std::move(parsed);
                armed_models_ = std::move(armed_models);
                engines_.clear();
                models_.clear();
                active_model_id_ = initial_model_id;
                active_state_ = FSMState::NOMINAL;
                state_entered_at_ = std::chrono::steady_clock::now();
                active_rate_hz_ = 0.0;
                next_admission_ = {};
                profiles_.clear();
                calibration_complete_ = false;
                contract_compliant_ = false;
                initialized_ = true;
                stop_requested_.store(false, std::memory_order_release);
                update_status_locked(0.0, 0.0, 0.0, false);
            }
            lifecycle_.reset();
            if (!lifecycle_.arm()) return fail(Status::Error, "runtime could not enter ARMED lifecycle state");
            return Status::Ok;
        } catch (const Error& error) {
            return fail(Status::Error, error.what());
        } catch (const std::exception& error) {
            return fail(Status::Error, std::string("runtime initialization failed: ") + error.what());
        }
    }

    Status start() {
        {
            std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
            if (!initialized()) return fail(Status::NotInitialized, "runtime is not initialized");
            if (running_.load(std::memory_order_acquire)) return Status::AlreadyRunning;
            stop_requested_.store(false, std::memory_order_release);
        }
        if (!calibration_complete()) {
            const Status calibration_status = recalibrate();
            if (calibration_status != Status::Ok) return calibration_status;
        }
        {
            std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
            if (stop_requested_.load(std::memory_order_acquire)) return Status::Ok;
            if (running_.exchange(true, std::memory_order_acq_rel)) return Status::AlreadyRunning;
        }
        control_loop();
        return status_snapshot().current_state == FSMState::SHUTDOWN ? Status::ThermalShutdown : Status::Ok;
    }

    Status stop() {
        bool was_running = false;
        {
            std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
            stop_requested_.store(true, std::memory_order_release);
            was_running = running_.exchange(false, std::memory_order_acq_rel);
        }
        control_cv_.notify_all();
        cancel_and_drain_outstanding_requests();
        if (!initialized()) return Status::NotInitialized;
        {
            std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
            if (const Status released = release_models_locked(); released != Status::Ok) return released;
        }
        static_cast<void>(was_running);
        return Status::Ok;
    }

    Status get_status(QoSStatus* status) const {
        if (status == nullptr) return const_cast<Impl*>(this)->fail(Status::Error, "QoS status output is null");
        *status = status_snapshot();
        return initialized() ? Status::Ok : Status::NotInitialized;
    }

    Status register_callback(EventType event, Callback callback) {
        if (!callback) return fail(Status::Error, "runtime callback is required");
        std::lock_guard<std::mutex> lock(callbacks_mutex_);
        callbacks_[event].push_back(std::move(callback));
        return Status::Ok;
    }

    Status recalibrate() {
        // A calibration iteration owns loaded model handles. Serialize it
        // with Initialize() and activation so those handles cannot be
        // replaced while an engine owns an in-flight request.
        std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
        if (!initialized()) return fail(Status::NotInitialized, "runtime is not initialized");
        if (running_.load(std::memory_order_acquire)) return fail(Status::Error, "calibration is not allowed while the control loop is running");
        if (!calibration_input_provider_) return fail(Status::Error, "calibration requires a workload-provided real input provider");
        if (const Status activation = activate_models_locked(); activation != Status::Ok) return activation;

        std::vector<ModelProfile> measured;
        std::vector<std::string> violations;
        QoSContract contract_copy;
        {
            std::shared_lock<std::shared_mutex> lock(state_mutex_);
            contract_copy = contract_;
        }
        for (const auto& model : contract_copy.models) {
            ModelBinding* binding = binding_for(model.id);
            if (binding == nullptr) return fail(Status::Error, "preloaded binding vanished during calibration: " + model.id);
            std::vector<double> samples;
            std::vector<double> powers;
            const auto invoke = [&]() -> Result<backend::InferenceResult> {
                auto inputs = calibration_input_provider_(model);
                if (!inputs) return inputs.error();
                backend::InferenceRequest request;
                request.model_handle = binding->handle.get();
                request.model_id = model.id;
                request.inputs = std::move(inputs.value());
                auto submitted = binding->engine->submit(std::move(request));
                if (!submitted) return submitted.error();
                auto result = binding->engine->wait(submitted.value(), kCalibrationInferenceTimeout);
                if (!result) return result.error();
                if (result.value().status != backend::InferenceStatus::Completed) {
                    return Error(ErrorCode::runtime_execution_failure, "calibration inference did not complete for " + model.id);
                }
                return result.value();
            };
            for (int iteration = 0; iteration < contract_copy.calibration.n_warmup; ++iteration) {
                auto warmup = invoke();
                if (!warmup) return fail(Status::Error, warmup.error().what());
            }
            for (int iteration = 0; iteration < contract_copy.calibration.n_measure; ++iteration) {
                auto result = invoke();
                if (!result) return fail(Status::Error, result.error().what());
                samples.push_back(result.value().latency_ms);
                if (const auto power = sensors_->read_power(); power && std::isfinite(*power)) powers.push_back(*power);
            }
            const auto switch_started = std::chrono::steady_clock::now();
            {
                std::unique_lock<std::shared_mutex> lock(state_mutex_);
                active_model_id_ = model.id;
            }
            const double switch_latency_us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - switch_started).count();
            const double p50 = percentile(samples, 0.50);
            const double p95 = percentile(samples, 0.95);
            const double p99 = percentile(samples, 0.99);
            const double power_mean = powers.empty() ? std::numeric_limits<double>::quiet_NaN()
                                                     : std::accumulate(powers.begin(), powers.end(), 0.0) / static_cast<double>(powers.size());
            measured.push_back({model.id, 1000.0 / p50, p50, p95, p99, power_mean, percentile(powers, 0.95), switch_latency_us});
        }
        bool any_feasible = false;
        for (const auto& profile : measured) {
            const auto model = std::find_if(contract_copy.models.begin(), contract_copy.models.end(), [&](const ModelSpec& candidate) {
                return candidate.id == profile.model_id;
            });
            const bool power_known = std::isfinite(profile.power_w_mean);
            const bool feasible = model != contract_copy.models.end() && model->quality_score >= contract_copy.constraints.min_quality_score &&
                                  profile.fps >= contract_copy.constraints.min_rate &&
                                  profile.latency_p99_ms <= contract_copy.constraints.max_latency_p99_ms && power_known &&
                                  profile.power_w_mean <= contract_copy.constraints.max_power_w;
            any_feasible = any_feasible || feasible;
            if (!feasible) violations.push_back(profile.model_id);
        }
        {
            std::unique_lock<std::shared_mutex> lock(state_mutex_);
            profiles_ = std::move(measured);
            calibration_complete_ = true;
            contract_compliant_ = any_feasible;
            const auto initial = models_.find(contract_.model_degradation_order.front());
            if (initial != models_.end()) active_model_id_ = initial->first;
            update_status_locked(status_.current_temp_c, status_.current_power_w, status_.predicted_temp_c, status_.telemetry_healthy);
        }
        if (!any_feasible && contract_copy.infeasible_policy == InfeasiblePolicy::RefuseStart) {
            return fail(Status::ContractInfeasible, "no calibrated model satisfies every measurable contract constraint");
        }
        if (!violations.empty()) emit(EventType::ContractViolation, status_snapshot());
        return Status::Ok;
    }

    Status calibration_report(std::string* report) const {
        if (report == nullptr) return const_cast<Impl*>(this)->fail(Status::Error, "calibration report output is null");
        std::shared_lock<std::shared_mutex> lock(state_mutex_);
        std::ostringstream json;
        json << "{\"calibration_complete\":" << (calibration_complete_ ? "true" : "false")
             << ",\"contract_compliant\":" << (contract_compliant_ ? "true" : "false") << ",\"profiles\":[";
        for (size_t index = 0; index < profiles_.size(); ++index) {
            const auto& profile = profiles_[index];
            if (index != 0) json << ',';
            json << "{\"model_id\":\"" << json_escape(profile.model_id) << "\",\"fps\":";
            append_json_number(json, profile.fps);
            json << ",\"latency_p50_ms\":";
            append_json_number(json, profile.latency_p50_ms);
            json << ",\"latency_p95_ms\":";
            append_json_number(json, profile.latency_p95_ms);
            json << ",\"latency_p99_ms\":";
            append_json_number(json, profile.latency_p99_ms);
            json << ",\"power_w_mean\":";
            append_json_number(json, profile.power_w_mean);
            json << ",\"switch_latency_us\":";
            append_json_number(json, profile.switch_latency_us);
            json << '}';
        }
        const auto thermal = predictor_.snapshot();
        json << "],\"thermal_model\":{\"a\":";
        append_json_number(json, thermal.a);
        json << ",\"b\":";
        append_json_number(json, thermal.b);
        json << ",\"c\":";
        append_json_number(json, thermal.c);
        json << ",\"observations\":" << thermal.observation_count << ",\"mean_prediction_error_c\":";
        append_json_number(json, thermal.mean_prediction_error_c);
        json << ",\"recalibration_needed\":" << (thermal.recalibration_needed ? "true" : "false") << "}}";
        *report = json.str();
        return Status::Ok;
    }

    Result<uint64_t> submit(std::vector<backend::Tensor> inputs, int priority, backend::StreamCallback stream_callback) {
        std::shared_ptr<backend::IBackendEngine> engine;
        backend::IModelHandle* handle = nullptr;
        std::string model_id;
        uint64_t runtime_request_id = 0;
        std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
        {
            std::unique_lock<std::shared_mutex> lock(state_mutex_);
            if (!initialized_) return Error(ErrorCode::init_failure, "runtime is not initialized");
            if (!running_.load(std::memory_order_acquire)) {
                return Error(ErrorCode::unavailable, "runtime control loop is not running");
            }
            if (active_state_ == FSMState::SHUTDOWN) return Error(ErrorCode::unavailable, "runtime is in thermal shutdown");
            const auto now = std::chrono::steady_clock::now();
            if (active_rate_hz_ > 0.0 && now < next_admission_) {
                ++status_.throttle_events_prevented;
                return Error(ErrorCode::resource_exhaustion, "runtime admission is rate-limited to " + std::to_string(active_rate_hz_) + " Hz");
            }
            const auto model = models_.find(active_model_id_);
            if (model == models_.end()) return Error(ErrorCode::init_failure, "active model binding is missing");
            engine = model->second.engine;
            handle = model->second.handle.get();
            model_id = model->first;
            if (active_rate_hz_ > 0.0) {
                next_admission_ = now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                    std::chrono::duration<double>(1.0 / active_rate_hz_));
            }
            runtime_request_id = next_runtime_request_id_++;
        }
        backend::InferenceRequest request;
        request.model_handle = handle;
        request.model_id = model_id;
        request.inputs = std::move(inputs);
        request.priority = priority;
        request.stream_callback = std::move(stream_callback);
        auto submitted = engine->submit(std::move(request));
        if (!submitted) return submitted.error();
        std::lock_guard<std::mutex> request_lock(requests_mutex_);
        requests_.emplace(runtime_request_id, RequestBinding{engine, submitted.value()});
        return runtime_request_id;
    }

    Result<backend::InferenceResult> wait(uint64_t runtime_request_id, std::chrono::milliseconds timeout) {
        RequestBinding request;
        {
            std::lock_guard<std::mutex> lock(requests_mutex_);
            const auto found = requests_.find(runtime_request_id);
            if (found == requests_.end()) return Error(ErrorCode::not_found, "runtime request ID not found: " + std::to_string(runtime_request_id));
            request = found->second;
        }
        auto result = request.engine->wait(request.backend_request_id, timeout);
        if (!result) return result.error();
        if (is_terminal(result.value().status)) {
            std::lock_guard<std::mutex> lock(requests_mutex_);
            requests_.erase(runtime_request_id);
        }
        if (result.value().status == backend::InferenceStatus::Completed) {
            std::unique_lock<std::shared_mutex> lock(state_mutex_);
            ++status_.inference_count;
        }
        return result.value();
    }

    Result<void> cancel(uint64_t runtime_request_id) {
        RequestBinding request;
        {
            std::lock_guard<std::mutex> lock(requests_mutex_);
            const auto found = requests_.find(runtime_request_id);
            if (found == requests_.end()) return Error(ErrorCode::not_found, "runtime request ID not found: " + std::to_string(runtime_request_id));
            request = found->second;
        }
        auto cancelled = request.engine->cancel(request.backend_request_id);
        if (!cancelled) return cancelled.error();
        return {};
    }

    std::string last_error() const {
        std::shared_lock<std::shared_mutex> lock(state_mutex_);
        return last_error_;
    }

    std::vector<backend::RegisteredBackend> registrations() const { return registry_->registrations(); }
    std::vector<hardware::AcceleratorInfo> accelerators() const { return hardware::LinuxAcceleratorInventory::discover(); }

private:
    void register_builtin_backends() {
#ifdef HAS_ONNX
        const auto result = registry_->register_factory("onnx", backend::ExecutionTarget::Cpu, [] {
            return std::shared_ptr<backend::IBackendEngine>(std::make_shared<backend::ONNXEngine>());
        });
        if (!result && result.error().code() != ErrorCode::already_exists) {
            logger_->log(LogLevel::error, "Runtime", result.error().what());
        }
#endif
#ifdef HAS_WHISPER
        const auto whisper_res = registry_->register_factory("whisper", backend::ExecutionTarget::Cpu, [] {
            return std::shared_ptr<backend::IBackendEngine>(std::make_shared<backend::WhisperEngine>());
        });
        if (!whisper_res && whisper_res.error().code() != ErrorCode::already_exists) {
            logger_->log(LogLevel::error, "Runtime", whisper_res.error().what());
        }
#endif
#ifdef HAS_ESPEAK
        const auto espeak_res = registry_->register_factory("espeak", backend::ExecutionTarget::Cpu, [] {
            return std::shared_ptr<backend::IBackendEngine>(std::make_shared<backend::ESpeakEngine>());
        });
        if (!espeak_res && espeak_res.error().code() != ErrorCode::already_exists) {
            logger_->log(LogLevel::error, "Runtime", espeak_res.error().what());
        }
#endif
    }

    bool initialized() const {
        std::shared_lock<std::shared_mutex> lock(state_mutex_);
        return initialized_;
    }

    bool calibration_complete() const {
        std::shared_lock<std::shared_mutex> lock(state_mutex_);
        return calibration_complete_;
    }

    // The caller holds lifecycle_mutex_. Runtime has received an explicit
    // activation request (Start/Recalibrate), so model and backend ownership
    // may now be created. Initialization must never call this helper.
    Status activate_models_locked() {
        if (lifecycle_.state() == WorkloadLifecycleState::Active) return Status::Ok;
        if (lifecycle_.state() != WorkloadLifecycleState::Armed) {
            return fail(Status::Error, "runtime activation requires the ARMED lifecycle state");
        }
        if (!lifecycle_.activate()) return fail(Status::Error, "runtime activation state transition failed");

        std::vector<ArmedModel> declarations;
        {
            std::shared_lock<std::shared_mutex> lock(state_mutex_);
            declarations.reserve(armed_models_.size());
            for (const auto& [model_id, model] : armed_models_) {
                static_cast<void>(model_id);
                declarations.push_back(model);
            }
        }

        std::unordered_map<std::string, std::shared_ptr<backend::IBackendEngine>> engines;
        std::unordered_map<std::string, ModelBinding> bindings;
        for (const auto& armed : declarations) {
            const std::string engine_key = armed.selection.backend_name + "@" + backend::to_string(armed.selection.target);
            auto engine = engines.find(engine_key);
            if (engine == engines.end()) {
                auto created = registry_->create(armed.selection);
                if (!created) return restore_armed_after_activation_failure(created.error().what());
                engine = engines.emplace(engine_key, std::move(created.value())).first;
            }
            auto handle = engine->second->load_model(armed.spec.id, armed.resolved_path);
            if (!handle) {
                return restore_armed_after_activation_failure("failed to load model '" + armed.spec.id + "': " + handle.error().what());
            }
            bindings.emplace(armed.spec.id, ModelBinding{armed.spec, engine->second, std::move(handle.value()), armed.selection});
        }
        if (bindings.empty()) return restore_armed_after_activation_failure("runtime has no model bindings to activate");

        {
            std::unique_lock<std::shared_mutex> lock(state_mutex_);
            engines_ = std::move(engines);
            models_ = std::move(bindings);
            const auto initial = models_.find(contract_.model_degradation_order.front());
            if (initial == models_.end()) {
                models_.clear();
                engines_.clear();
                lock.unlock();
                return restore_armed_after_activation_failure("initial model is missing after activation");
            }
            active_model_id_ = initial->first;
            update_status_locked(status_.current_temp_c, status_.current_power_w, status_.predicted_temp_c,
                                 status_.telemetry_healthy);
        }
        return Status::Ok;
    }

    Status restore_armed_after_activation_failure(const std::string& reason) {
        // Activation is transactional: an unsuccessful model/backend load
        // leaves the runtime passive and eligible for a corrected retry.
        lifecycle_.reset();
        static_cast<void>(lifecycle_.arm());
        return fail(Status::Error, reason);
    }

    // The caller holds lifecycle_mutex_ and has drained inference requests.
    // Clear model handles before backend engines so plugin C-ABI unload hooks
    // and native session destructors run in reverse ownership order.
    Status release_models_locked() {
        if (lifecycle_.state() == WorkloadLifecycleState::Armed) return Status::Ok;
        if (lifecycle_.state() != WorkloadLifecycleState::Active) {
            return fail(Status::Error, "runtime release requires the ACTIVE lifecycle state");
        }
        {
            std::unique_lock<std::shared_mutex> lock(state_mutex_);
            active_model_id_.clear();
            models_.clear();
            engines_.clear();
            profiles_.clear();
            calibration_complete_ = false;
            contract_compliant_ = false;
            update_status_locked(status_.current_temp_c, status_.current_power_w, status_.predicted_temp_c,
                                 status_.telemetry_healthy);
        }
        if (!lifecycle_.deactivate()) return fail(Status::Error, "runtime release state transition failed");
        return Status::Ok;
    }

    ModelBinding* binding_for(const std::string& model_id) {
        std::shared_lock<std::shared_mutex> lock(state_mutex_);
        const auto found = models_.find(model_id);
        return found == models_.end() ? nullptr : &found->second;
    }

    Status fail(Status status, const std::string& message) {
        {
            std::unique_lock<std::shared_mutex> lock(state_mutex_);
            last_error_ = message;
            status_.last_error = message;
        }
        logger_->log(LogLevel::error, "Runtime", message);
        return status;
    }

    void clear_error() {
        std::unique_lock<std::shared_mutex> lock(state_mutex_);
        last_error_.clear();
        status_.last_error.clear();
    }

    QoSStatus status_snapshot() const {
        std::shared_lock<std::shared_mutex> lock(state_mutex_);
        return status_;
    }

    void update_status_locked(double temperature_c, double power_w, double predicted_c, bool telemetry_healthy) {
        status_.current_state = active_state_;
        status_.current_rate_hz = active_rate_hz_;
        status_.current_temp_c = temperature_c;
        status_.current_power_w = power_w;
        status_.predicted_temp_c = predicted_c;
        status_.telemetry_healthy = telemetry_healthy;
        status_.calibration_complete = calibration_complete_;
        status_.contract_compliant = contract_compliant_;
        status_.active_model_id = active_model_id_;
        const auto model = models_.find(active_model_id_);
        if (model != models_.end()) {
            status_.active_backend = model->second.selection.backend_name + "@" + backend::to_string(model->second.selection.target);
            status_.current_quality_score = model->second.spec.quality_score;
            const auto profile = std::find_if(profiles_.begin(), profiles_.end(), [&](const ModelProfile& candidate) {
                return candidate.model_id == active_model_id_;
            });
            status_.current_latency_p99_ms = profile == profiles_.end() ? 0.0 : profile->latency_p99_ms;
        } else {
            status_.active_backend.clear();
            status_.current_quality_score = 0.0;
            status_.current_latency_p99_ms = 0.0;
        }
        status_.last_error = last_error_;
    }

    std::string desired_model_for(const FSMState& state) const {
        if (contract_.model_degradation_order.empty()) return {};
        if (state == FSMState::NOMINAL) return contract_.model_degradation_order.front();
        if (state == FSMState::MODEL_ADAPTED && contract_.model_degradation_order.size() > 1) return contract_.model_degradation_order[1];
        return contract_.model_degradation_order.back();
    }

    double desired_rate_for(const FSMState& state) const {
        if (state == FSMState::RATE_REDUCED) return contract_.constraints.min_rate;
        if (state == FSMState::EMERGENCY) return std::max(1.0, contract_.constraints.min_rate * 0.1);
        if (state == FSMState::SHUTDOWN) return 0.0;
        return 0.0;
    }

    FSMState decide_state(const FSMState& current, const std::chrono::steady_clock::time_point state_entered_at,
                          double temperature_c, double predicted_c, const std::chrono::steady_clock::time_point now) const {
        const auto& thresholds = contract_.thermal_thresholds;
        if (temperature_c >= thresholds.t_shutdown) return FSMState::SHUTDOWN;
        if (temperature_c >= thresholds.t_hard) return FSMState::EMERGENCY;
        const auto dwell = std::chrono::duration_cast<std::chrono::seconds>(now - state_entered_at).count();
        if (current == FSMState::NOMINAL && predicted_c >= thresholds.t_warn) return FSMState::MODEL_ADAPTED;
        if (current == FSMState::MODEL_ADAPTED) {
            if (predicted_c >= thresholds.t_action) return FSMState::LIGHT_MODEL;
            if (temperature_c < thresholds.t_safe && dwell >= 10) return FSMState::NOMINAL;
        }
        if (current == FSMState::LIGHT_MODEL) {
            if (temperature_c >= thresholds.t_crit) return FSMState::RATE_REDUCED;
            if (temperature_c < thresholds.t_warn && dwell >= 10) return FSMState::MODEL_ADAPTED;
        }
        if (current == FSMState::RATE_REDUCED) {
            if (temperature_c < thresholds.t_action && dwell >= 20) return FSMState::LIGHT_MODEL;
        }
        if (current == FSMState::EMERGENCY && temperature_c < thresholds.t_crit && dwell >= 45) return FSMState::RATE_REDUCED;
        return current;
    }

    void control_loop() {
        const auto interval = std::chrono::milliseconds(std::max(1, contract_.policy.control_interval_ms));
        auto next_tick = std::chrono::steady_clock::now();
        while (running_.load(std::memory_order_acquire)) {
            control_tick();
            next_tick += interval;
            std::unique_lock<std::mutex> lock(control_mutex_);
            control_cv_.wait_until(lock, next_tick, [this] { return !running_.load(std::memory_order_acquire); });
        }
    }

    void control_tick() {
        const auto temperature = sensors_->read_temperature();
        const auto power = sensors_->read_power();
        if (!temperature || !std::isfinite(*temperature)) {
            transition_to(FSMState::SHUTDOWN, std::numeric_limits<double>::quiet_NaN(), 0.0, std::numeric_limits<double>::quiet_NaN(), false);
            fail(Status::ThermalShutdown, "temperature telemetry is unavailable; entering fail-safe shutdown");
            running_.store(false, std::memory_order_release);
            cancel_and_drain_outstanding_requests();
            return;
        }
        const bool power_available = power && std::isfinite(*power);
        const double actual_power = power_available ? *power : std::numeric_limits<double>::quiet_NaN();
        if (power_available) predictor_.update(*temperature, actual_power);
        const double predicted = power_available ? predictor_.predict(*temperature, actual_power, static_cast<size_t>(std::max(0, contract_.policy.prediction_horizon_steps)))
                                                 : *temperature + 5.0;
        const auto state_snapshot = [&] {
            std::shared_lock<std::shared_mutex> lock(state_mutex_);
            return std::pair{active_state_, state_entered_at_};
        }();
        const FSMState next = decide_state(state_snapshot.first, state_snapshot.second, *temperature, predicted,
                                           std::chrono::steady_clock::now());
        if (next != state_snapshot.first) transition_to(next, *temperature, actual_power, predicted, power_available);
        else {
            bool contract_violated = false;
            QoSStatus status;
            std::unique_lock<std::shared_mutex> lock(state_mutex_);
            update_status_locked(*temperature, actual_power, predicted, power_available);
            if (*temperature > contract_.constraints.max_temp_c || (power_available && actual_power > contract_.constraints.max_power_w)) {
                ++status_.violation_count;
                contract_violated = true;
                status = status_;
            }
            lock.unlock();
            if (contract_violated) emit(EventType::ContractViolation, std::move(status));
        }
        const auto thermal = predictor_.snapshot();
        if (thermal.recalibration_needed) emit(EventType::ThermalWarning, status_snapshot());
        if (next == FSMState::SHUTDOWN) {
            running_.store(false, std::memory_order_release);
            cancel_and_drain_outstanding_requests();
        }
    }

    void transition_to(const FSMState& state, double temperature_c, double power_w, double predicted_c, bool telemetry_healthy) {
        EventType event = EventType::StateChange;
        QoSStatus copied;
        {
            std::unique_lock<std::shared_mutex> lock(state_mutex_);
            active_state_ = state;
            state_entered_at_ = std::chrono::steady_clock::now();
            const std::string desired_model = desired_model_for(state);
            if (models_.contains(desired_model)) active_model_id_ = desired_model;
            active_rate_hz_ = desired_rate_for(state);
            next_admission_ = {};
            if (state == FSMState::EMERGENCY) event = EventType::Emergency;
            if (state == FSMState::SHUTDOWN) event = EventType::Shutdown;
            if (state == FSMState::MODEL_ADAPTED || state == FSMState::LIGHT_MODEL || state == FSMState::RATE_REDUCED) event = EventType::ThermalWarning;
            update_status_locked(temperature_c, power_w, predicted_c, telemetry_healthy);
            copied = status_;
        }
        emit(event, copied);
    }

    void emit(EventType event, QoSStatus status) {
        std::lock_guard<std::mutex> lock(callback_mutex_);
        if (callback_queue_.size() >= kCallbackQueueLimit) {
            {
                std::unique_lock<std::shared_mutex> status_lock(state_mutex_);
                ++status_.callback_overflow_count;
            }
            logger_->log(LogLevel::error, "Runtime", "callback queue capacity exceeded; event was recorded as overflow");
            return;
        }
        callback_queue_.push_back({event, std::move(status)});
        callback_cv_.notify_one();
    }

    void callback_loop(std::stop_token token) {
        while (!token.stop_requested()) {
            CallbackEvent event;
            {
                std::unique_lock<std::mutex> lock(callback_mutex_);
                callback_cv_.wait(lock, [this, &token] { return token.stop_requested() || callback_stopping_ || !callback_queue_.empty(); });
                if ((token.stop_requested() || callback_stopping_) && callback_queue_.empty()) return;
                event = std::move(callback_queue_.front());
                callback_queue_.pop_front();
            }
            std::vector<Callback> callbacks;
            {
                std::lock_guard<std::mutex> lock(callbacks_mutex_);
                const auto found = callbacks_.find(event.type);
                if (found != callbacks_.end()) callbacks = found->second;
            }
            for (const auto& callback : callbacks) {
                try {
                    callback(event.status);
                } catch (const std::exception& error) {
                    logger_->log(LogLevel::error, "Runtime", std::string("runtime callback threw: ") + error.what());
                } catch (...) {
                    logger_->log(LogLevel::error, "Runtime", "runtime callback threw a non-standard exception");
                }
            }
        }
    }

    void cancel_and_drain_outstanding_requests() {
        std::vector<RequestBinding> requests;
        {
            std::lock_guard<std::mutex> lock(requests_mutex_);
            for (const auto& [id, request] : requests_) {
                static_cast<void>(id);
                requests.push_back(request);
            }
            requests_.clear();
        }
        for (const auto& request : requests) {
            auto cancelled = request.engine->cancel(request.backend_request_id);
            if (!cancelled) logger_->log(LogLevel::warning, "Runtime", std::string("failed to cancel request during stop: ") + cancelled.error().what());
        }
        for (const auto& request : requests) {
            auto completed = request.engine->wait(request.backend_request_id, kCalibrationInferenceTimeout);
            if (!completed) {
                logger_->log(LogLevel::error, "Runtime", std::string("request did not reach a terminal state during shutdown: ") + completed.error().what());
            }
        }
    }

    std::shared_ptr<backend::BackendRegistry> registry_;
    std::unique_ptr<ISensorProvider> sensors_;
    CalibrationInputProvider calibration_input_provider_;
    std::shared_ptr<Logger> logger_;
    RlsThermalPredictor predictor_;

    mutable std::mutex lifecycle_mutex_;
    WorkloadLifecycle lifecycle_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_requested_{false};
    mutable std::shared_mutex state_mutex_;
    bool initialized_{false};
    QoSContract contract_{};
    std::unordered_map<std::string, ArmedModel> armed_models_;
    std::unordered_map<std::string, std::shared_ptr<backend::IBackendEngine>> engines_;
    std::unordered_map<std::string, ModelBinding> models_;
    std::vector<ModelProfile> profiles_;
    bool calibration_complete_{false};
    bool contract_compliant_{false};
    FSMState active_state_{FSMState::NOMINAL};
    std::chrono::steady_clock::time_point state_entered_at_{std::chrono::steady_clock::now()};
    std::string active_model_id_;
    double active_rate_hz_{0.0};
    std::chrono::steady_clock::time_point next_admission_{};
    std::string last_error_;
    QoSStatus status_{};

    mutable std::mutex requests_mutex_;
    std::unordered_map<uint64_t, RequestBinding> requests_;
    uint64_t next_runtime_request_id_{1};

    mutable std::mutex control_mutex_;
    std::condition_variable control_cv_;
    std::jthread callback_thread_;
    std::mutex callback_mutex_;
    std::condition_variable callback_cv_;
    bool callback_stopping_{false};
    std::deque<CallbackEvent> callback_queue_;
    std::mutex callbacks_mutex_;
    std::map<EventType, std::vector<Callback>> callbacks_;
};

Runtime::Runtime() : impl_(std::make_unique<Impl>(RuntimeDependencies{})) {}
Runtime::Runtime(RuntimeDependencies dependencies) : impl_(std::make_unique<Impl>(std::move(dependencies))) {}
Runtime::~Runtime() = default;

Status Runtime::Initialize(const std::string& contract_path) { return impl_->initialize(contract_path); }
Status Runtime::Start() { return impl_->start(); }
Status Runtime::Stop() { return impl_->stop(); }
Status Runtime::GetStatus(QoSStatus* status) const { return impl_->get_status(status); }
Status Runtime::RegisterCallback(EventType event, Callback callback) { return impl_->register_callback(event, std::move(callback)); }
Status Runtime::Recalibrate() { return impl_->recalibrate(); }
Status Runtime::GetCalibrationReport(std::string* report) const { return impl_->calibration_report(report); }
Result<uint64_t> Runtime::Submit(std::vector<backend::Tensor> inputs, int priority, backend::StreamCallback callback) {
    return impl_->submit(std::move(inputs), priority, std::move(callback));
}
Result<backend::InferenceResult> Runtime::Wait(uint64_t request_id, std::chrono::milliseconds timeout) { return impl_->wait(request_id, timeout); }
Result<void> Runtime::Cancel(uint64_t request_id) { return impl_->cancel(request_id); }
std::string Runtime::LastError() const { return impl_->last_error(); }
std::vector<backend::RegisteredBackend> Runtime::RegisteredBackends() const { return impl_->registrations(); }
std::vector<hardware::AcceleratorInfo> Runtime::DiscoverAccelerators() const { return impl_->accelerators(); }

} // namespace arise
