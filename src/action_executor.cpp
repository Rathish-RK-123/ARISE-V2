#include "arise/action_executor.hpp"
#include "arise/wal/workload_plugin.hpp"
#include <filesystem>
#include <fstream>
#ifdef HAS_OPENCV
#include "arise/camera_pipeline.hpp"
#endif

namespace arise {

ActionExecutor::ActionExecutor(std::shared_ptr<EventBus<DaemonEvent>> daemon_bus,
                               std::shared_ptr<EventBus<InferenceEvent>> inference_bus,
                               std::shared_ptr<Logger> logger,
                               std::shared_ptr<PolicyEngine> policy_engine,
                               std::shared_ptr<backend::InferenceManager> inference_manager,
                               std::shared_ptr<TelemetryEngine> telemetry,
                               std::shared_ptr<CameraPipeline> camera,
                               std::shared_ptr<wal::WorkloadPlugin> plugin)
    : daemon_bus_(std::move(daemon_bus)),
      inference_bus_(std::move(inference_bus)),
      logger_(std::move(logger)),
      policy_engine_(std::move(policy_engine)),
      inference_manager_(std::move(inference_manager)),
      telemetry_(std::move(telemetry)),
      camera_(std::move(camera)),
      plugin_(std::move(plugin)) {
    
    if (plugin_) {
        plugin_->register_actions(action_registry_);
    }

    stop_sub_ = daemon_bus_->subscribe([this](const DaemonEvent& e) {
        if (e.type == DaemonEvent::Type::Stop || e.type == DaemonEvent::Type::Shutdown || e.type == DaemonEvent::Type::FatalError) {
            stop();
        }
    });
}

ActionExecutor::~ActionExecutor() {
    stop();
}

void ActionExecutor::start() {
    if (running_.exchange(true)) return;
    logger_->log(LogLevel::info, "ActionExecutor", "Starting execution loop");
    executor_thread_ = std::jthread(&ActionExecutor::execution_loop, this);
}

void ActionExecutor::stop() {
    if (running_.exchange(false)) {
        if (executor_thread_.joinable()) {
            executor_thread_.request_stop();
            executor_thread_.join();
        }
        logger_->log(LogLevel::info, "ActionExecutor", "Stopped execution loop");
    }
}

void ActionExecutor::execution_loop(std::stop_token stoken) {
    try {
        while (!stoken.stop_requested()) {
            auto start_time = std::chrono::steady_clock::now();
            
            auto snap = telemetry_->get_latest_snapshot();
            wal::TelemetrySnapshot tsnap = {
                {"temp_cpu", snap.current_temp_c},
                {"power_total", snap.current_power_w}
            };
            PolicyDecision decision = policy_engine_->evaluate_tick(tsnap);

            if (decision.shutdown_requested) {
                logger_->log(LogLevel::critical, "ActionExecutor", "Shutdown requested by policy");
                daemon_bus_->publish({DaemonEvent::Type::Shutdown});
                break;
            }

            auto active_model_id = inference_manager_->get_active_model_id();
            if (active_model_id != decision.target_model_id && !decision.target_model_id.empty()) {
                auto res = inference_manager_->switch_model(decision.target_model_id);
                if (!res) {
                    logger_->log(LogLevel::error, "ActionExecutor", std::string("Failed to switch model: ") + res.error().what());
                } else {
                    logger_->log(LogLevel::info, "ActionExecutor", "Model adaptation executed: " + active_model_id + " -> " + decision.target_model_id);
                    action_registry_.execute("switch_model", decision.target_model_id);
                    active_model_id = decision.target_model_id;
                }
            }

            // Workload-agnostic execution: query model spec for tensor input shape
            auto spec_opt = inference_manager_->get_model_spec(active_model_id);
            std::vector<int64_t> shape;
            if (spec_opt && !spec_opt->input_shape.empty()) {
                shape.assign(spec_opt->input_shape.begin(), spec_opt->input_shape.end());
            } else {
                shape = {1};
            }

            size_t num_elements = 1;
            for (auto dim : shape) {
                if (dim > 0) num_elements *= static_cast<size_t>(dim);
            }

#ifdef HAS_OPENCV
            auto frame_res = camera_ ? camera_->get_latest_frame_normalized() : Result<std::vector<float>>(Error(ErrorCode::not_found, "no camera"));
#else
            auto frame_res = Result<std::vector<float>>(Error(ErrorCode::not_found, "no camera"));
#endif

            std::vector<float> synthetic_buffer;
            if (!frame_res) {
                synthetic_buffer.resize(num_elements, 0.5f);
            }
            auto& active_buffer = frame_res ? frame_res.value() : synthetic_buffer;
            if (active_buffer.size() != num_elements) {
                active_buffer.resize(num_elements, 0.5f);
            }

            backend::Tensor input_tensor;
            input_tensor.name = "input";
            input_tensor.shape = shape;
            input_tensor.data_type = backend::DataType::Float32;
            input_tensor.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(active_buffer.data()), 
                                                   active_buffer.size() * sizeof(float));

            std::vector<backend::Tensor> inputs = {input_tensor};
            std::vector<backend::Tensor> outputs;

            auto infer_start = std::chrono::steady_clock::now();
            auto infer_res = inference_manager_->infer(inputs, outputs);
            auto infer_end = std::chrono::steady_clock::now();

            if (!infer_res) {
                logger_->log(LogLevel::error, "ActionExecutor", std::string("Inference failed: ") + infer_res.error().what());
            } else {
                double latency_ms = std::chrono::duration<double, std::milli>(infer_end - infer_start).count();
                uint64_t count = ++inference_count_;

                InferenceEvent evt;
                evt.timestamp = std::chrono::system_clock::now();
                evt.inference_count = count;
                evt.state = decision.state.val;
                evt.backend = "ONNX";
                evt.model_id = active_model_id;
                evt.latency_ms = latency_ms;
                evt.temp_c = snap.current_temp_c;
                evt.power_w = snap.current_power_w;
                evt.throttled = snap.is_throttled;

                if (inference_bus_) {
                    inference_bus_->publish(evt);
                }

                // Export human-readable CLI status file
                std::string run_dir = "/run/arise";
                if (const char* env = std::getenv("ARISE_RUN_DIR")) {
                    run_dir = env;
                } else {
                    std::error_code ec;
                    std::filesystem::create_directories("/run/arise", ec);
                    std::ofstream test_file("/run/arise/.perm_test");
                    if (test_file.is_open()) {
                        test_file.close();
                        std::filesystem::remove("/run/arise/.perm_test", ec);
                    } else {
                        run_dir = "/tmp/arise";
                    }
                }
                std::error_code ec2;
                std::filesystem::create_directories(run_dir, ec2);
                std::ofstream sf(run_dir + "/status.json", std::ios::trunc);
                if (sf.is_open()) {
                    sf << "{\n"
                       << "  \"state\": \"" << evt.state << "\",\n"
                       << "  \"active_model_id\": \"" << active_model_id << "\",\n"
                       << "  \"temp_c\": " << snap.current_temp_c << ",\n"
                       << "  \"power_w\": " << snap.current_power_w << ",\n"
                       << "  \"throttled\": " << (snap.is_throttled ? "true" : "false") << ",\n"
                       << "  \"recalibration_needed\": " << (policy_engine_->is_recalibration_needed() ? "true" : "false") << ",\n"
                       << "  \"inference_count\": " << count << "\n"
                       << "}\n";
                }

                logger_->log(LogLevel::info, "ActionExecutor",
                    "Inference #" + std::to_string(count) + 
                    " | State: " + evt.state + 
                    " | Model: " + active_model_id + 
                    " | Backend: ONNX" + 
                    " | Latency: " + std::to_string(latency_ms) + "ms" + 
                    " | Temp: " + std::to_string(snap.current_temp_c) + "C" + 
                    " | Power: " + std::to_string(snap.current_power_w) + "W");
            }

            auto end_time = std::chrono::steady_clock::now();
            auto duration = end_time - start_time;
            
            double target_rate = decision.target_rate.value_or(1000.0); 
            if (target_rate > 0) {
                auto frame_budget = std::chrono::milliseconds(static_cast<int>(1000.0 / target_rate));
                // Base control frequency is 200ms
                auto wait_time = std::max(std::chrono::milliseconds(200), frame_budget);
                if (duration < wait_time) {
                    std::this_thread::sleep_until(start_time + wait_time);
                }
            }
        }
    } catch (const std::exception& e) {
        logger_->log(LogLevel::critical, "ActionExecutor", std::string("Exception in executor loop: ") + e.what());
        daemon_bus_->publish({DaemonEvent::Type::FatalError});
    } catch (...) {
        logger_->log(LogLevel::critical, "ActionExecutor", "Unknown exception in executor loop");
        daemon_bus_->publish({DaemonEvent::Type::FatalError});
    }
}

} // namespace arise
