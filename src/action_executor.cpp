#include "arise/action_executor.hpp"
#include "arise/wal/workload_plugin.hpp"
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
                               std::shared_ptr<CameraPipeline> camera)
    : daemon_bus_(std::move(daemon_bus)),
      inference_bus_(std::move(inference_bus)),
      logger_(std::move(logger)),
      policy_engine_(std::move(policy_engine)),
      inference_manager_(std::move(inference_manager)),
      telemetry_(std::move(telemetry)),
      camera_(std::move(camera)) {
    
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

            auto current_model = inference_manager_->get_active_model_id();
            if (current_model != decision.target_model_id && !decision.target_model_id.empty()) {
                auto res = inference_manager_->switch_model(decision.target_model_id);
                if (!res) {
                    logger_->log(LogLevel::error, "ActionExecutor", std::string("Failed to switch model: ") + res.error().what());
                }
            }

            // Real inference execution
#ifdef HAS_OPENCV
            auto frame_res = camera_ ? camera_->get_latest_frame_normalized() : Result<std::vector<float>>(Error(ErrorCode::not_found, "no camera"));
#else
            auto frame_res = Result<std::vector<float>>(Error(ErrorCode::not_found, "no camera"));
#endif
            if (!frame_res) {
                logger_->log(LogLevel::debug, "ActionExecutor", "No camera frame available yet, skipping inference");
            } else {
                auto active_model_id = inference_manager_->get_active_model_id();
                
                // Convert frame vector to Tensor representation for inference
                std::vector<int64_t> shape;
                // Determine shape dynamically from the active contract if possible
                // Using generic [1, H, W, 3] layout, assuming 640x640 input for example
                if (active_model_id.find("320") != std::string::npos) {
                    shape = {1, 320, 320, 3};
                } else if (active_model_id.find("480") != std::string::npos) {
                    shape = {1, 480, 480, 3};
                } else {
                    shape = {1, 640, 640, 3};
                }

                backend::Tensor input_tensor;
                input_tensor.name = "images";
                input_tensor.shape = shape;
                input_tensor.data_type = backend::DataType::Float32;
                input_tensor.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(frame_res.value().data()), 
                                                       frame_res.value().size() * sizeof(float));

                std::vector<backend::Tensor> inputs = {input_tensor};
                
                // Allocate mock output tensor matching Yolov8 output (e.g. 1x84x8400)
                std::vector<float> out_data(84 * 8400); 
                backend::Tensor output_tensor;
                output_tensor.name = "output0";
                output_tensor.shape = {1, 84, 8400};
                output_tensor.data_type = backend::DataType::Float32;
                output_tensor.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(out_data.data()), 
                                                        out_data.size() * sizeof(float));

                std::vector<backend::Tensor> outputs = {output_tensor};

                auto infer_start = std::chrono::steady_clock::now();
                auto infer_res = inference_manager_->infer(inputs, outputs);
                auto infer_end = std::chrono::steady_clock::now();

                if (!infer_res) {
                    logger_->log(LogLevel::error, "ActionExecutor", std::string("Inference failed: ") + infer_res.error().what());
                } else {
                    double latency_ms = std::chrono::duration<double, std::milli>(infer_end - infer_start).count();
                    
                    InferenceEvent evt;
                    evt.timestamp = std::chrono::system_clock::now();
                    evt.model_id = active_model_id;
                    evt.temp_c = snap.current_temp_c;
                    evt.throttled = snap.is_throttled;
                    evt.latency_ms = latency_ms;
                    inference_bus_->publish(evt);
                }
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
