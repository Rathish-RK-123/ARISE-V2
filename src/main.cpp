#include "arise/daemon.hpp"
#include "arise/fsm.hpp"
#include "arise/safety.hpp"
#include "arise/contract.hpp"
#include "arise/telemetry.hpp"
#include "arise/calibration.hpp"
#include "arise/backend/inference_manager.hpp"
// Removed hardcoded ONNX engine include
#include "arise/policy_engine.hpp"
#include "arise/action_executor.hpp"
#ifdef HAS_OPENCV
#include "arise/camera_pipeline.hpp"
#endif
#include "arise/ina219_provider.hpp"
#include "arise/linux_sensor_provider.hpp"
#include "arise/wal/plugin_manager.hpp"

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <filesystem>
#include <iostream>

namespace {
    std::atomic<bool> g_shutdown_requested{false};
    std::atomic<int> g_exit_code{EXIT_SUCCESS};
}

extern "C" void arise_signal_handler(int /*sig*/) {
    g_shutdown_requested.store(true, std::memory_order_relaxed);
}

class CompositeSensorProvider : public arise::ISensorProvider {
public:
    CompositeSensorProvider() {
        linux_provider_ = std::make_unique<arise::LinuxSensorProvider>();
        ina219_provider_ = std::make_unique<arise::INA219Provider>();
    }
    std::optional<double> read_temperature() override { return linux_provider_->read_temperature(); }
    std::optional<double> read_power() override {
        auto power = ina219_provider_->read_power();
        if (power) return power;
        return linux_provider_->read_power();
    }
    std::optional<double> read_cpu_freq() override { return linux_provider_->read_cpu_freq(); }
    std::optional<bool> read_throttle_status() override { return linux_provider_->read_throttle_status(); }
    std::string get_metadata() const override {
        return linux_provider_->get_metadata() + " + " + ina219_provider_->get_metadata();
    }
private:
    std::unique_ptr<arise::LinuxSensorProvider> linux_provider_;
    std::unique_ptr<arise::INA219Provider> ina219_provider_;
};

int main(int argc, char** argv) {
    std::signal(SIGINT, arise_signal_handler);
    std::signal(SIGTERM, arise_signal_handler);
    std::signal(SIGQUIT, arise_signal_handler);

    std::string config_path = "/etc/arise/arise.yaml";
    if (argc > 1) {
        config_path = argv[1];
    }

    auto daemon = std::make_unique<arise::Daemon>();
    auto logger = daemon->get_logger();
    auto daemon_bus = daemon->get_event_bus();

    std::string run_dir = "/run/arise";
    if (const char* env = std::getenv("ARISE_RUN_DIR")) {
        run_dir = env;
    }
    std::string last_exit_code_path = run_dir + "/last_exit_code";
    if (std::filesystem::exists(last_exit_code_path)) {
        std::ifstream f(last_exit_code_path);
        int last_code = 0;
        if (f >> last_code && last_code == arise::SafetyLayer::EXIT_CODE_SHUTDOWN) {
            logger->log(arise::LogLevel::warning, "main", "Previous thermal shutdown marker " + last_exit_code_path + " (exit code 100) found at startup. Please check hardware.");
        }
    }
    logger->log(arise::LogLevel::info, "main", "ARISE edge daemon starting");

    try {
        auto contract = arise::ContractParser::parse(config_path);
        
        auto sub = daemon_bus->subscribe([&](arise::DaemonEvent const& event) {
            if (event.type == arise::DaemonEvent::Type::Shutdown) {
                g_exit_code.store(arise::SafetyLayer::EXIT_CODE_SHUTDOWN, std::memory_order_relaxed);
                g_shutdown_requested.store(true, std::memory_order_relaxed);
            } else if (event.type == arise::DaemonEvent::Type::FatalError || event.type == arise::DaemonEvent::Type::Stop) {
                g_shutdown_requested.store(true, std::memory_order_relaxed);
            }
        });

        auto safety = std::make_unique<arise::SafetyLayer>(daemon_bus, logger);
        safety->start();

        auto sensor_provider = std::make_unique<CompositeSensorProvider>();
        auto sensor_ptr = sensor_provider.get();
        auto telemetry = std::make_shared<arise::TelemetryEngine>(std::move(sensor_provider), logger);
        telemetry->start();

        arise::wal::PluginManager plugin_manager(logger);
        std::string plugin_dir = "/etc/arise/plugins";
        if (const char* env_dir = std::getenv("ARISE_PLUGIN_DIR")) {
            plugin_dir = env_dir;
        } else if (std::filesystem::exists("./build/arise_plugin_cv.so") || std::filesystem::exists("./build/libarise_plugin_cv.so")) {
            plugin_dir = "./build";
        } else if (std::filesystem::exists("./arise_plugin_cv.so") || std::filesystem::exists("./libarise_plugin_cv.so")) {
            plugin_dir = ".";
        }
        plugin_manager.discover_plugins(plugin_dir);

        auto plugin = plugin_manager.activate_plugin(contract.workload_type);
        if (!plugin) {
            throw std::runtime_error("No valid plugin found for workload_type: " + contract.workload_type);
        }

        // Use plugin to create backend engine (backend name is hardcoded in contract parsing for now, or just default to ONNX)
        const char* backend_name = "ONNX";
        if (!contract.models.empty() && !contract.models.front().backend.empty()) {
            backend_name = contract.models.front().backend.c_str();
        }
        auto backend_engine = plugin->create_backend(backend_name);
        if (!backend_engine) {
            throw std::runtime_error(std::string("Plugin failed to create backend engine: ") + backend_name);
        }

        auto inference_manager = std::make_shared<arise::backend::InferenceManager>(backend_engine, logger);
        auto init_res = inference_manager->initialize(contract);
        if (!init_res) {
            throw std::runtime_error(std::string("Inference manager init failed: ") + init_res.error().what());
        }

        std::shared_ptr<CameraPipeline> camera = nullptr;
        [[maybe_unused]] bool camera_active = false;
#ifdef HAS_OPENCV
        camera = std::make_shared<arise::CameraPipeline>(logger, 640, 640);
        if (camera->initialize(0)) {
            camera->start();
            camera_active = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(500)); 
        } else {
            logger->log(arise::LogLevel::warning, "main", "Camera init failed. Running in DEGRADED/MOCK mode for calibration frame.");
        }
#endif

        arise::CalibrationModule calibration(contract, logger, daemon_bus);
        
        for (const auto& m : contract.models) {
            calibration.set_inference_fn(m.id, [&, m_spec = m]() -> double {
                inference_manager->switch_model(m_spec.id);
                
#ifdef HAS_OPENCV
                auto frame_res = camera_active ? camera->get_latest_frame_normalized() : arise::Result<std::vector<float>>(arise::Error(arise::ErrorCode::not_found, ""));
#else
                auto frame_res = arise::Result<std::vector<float>>(arise::Error(arise::ErrorCode::not_found, ""));
#endif
                
                std::vector<int64_t> shape;
                if (!m_spec.input_shape.empty()) {
                    shape.assign(m_spec.input_shape.begin(), m_spec.input_shape.end());
                } else {
                    shape = {1};
                }
                
                size_t num_elements = 1;
                for (auto dim : shape) {
                    if (dim > 0) num_elements *= static_cast<size_t>(dim);
                }
                
                std::vector<float> synthetic_buffer;
                if (!frame_res) {
                    synthetic_buffer.resize(num_elements, 0.5f);
                }
                
                auto& active_buffer = frame_res ? frame_res.value() : synthetic_buffer;
                if (active_buffer.size() != num_elements) {
                    active_buffer.resize(num_elements, 0.5f);
                }
                
                arise::backend::Tensor input_tensor{"input", shape, arise::backend::DataType::Float32, 
                    std::span<uint8_t>(reinterpret_cast<uint8_t*>(active_buffer.data()), active_buffer.size() * sizeof(float))};
                std::vector<arise::backend::Tensor> inputs = {input_tensor};
                std::vector<arise::backend::Tensor> outputs;
                
                auto start = std::chrono::steady_clock::now();
                auto res = inference_manager->infer(inputs, outputs);
                auto end = std::chrono::steady_clock::now();
                
                if (!res) {
                    logger->log(arise::LogLevel::error, "main", "Inference failed during calibration for model " + m_spec.id + ": " + res.error().what());
                    return 1000.0;
                }
                return std::chrono::duration<double, std::milli>(end - start).count();
            });
            
            calibration.set_switch_fn(m.id, [&, m_id = m.id]() -> double {
                // Ensure a different model is active first if possible
                auto start = std::chrono::steady_clock::now();
                inference_manager->switch_model(m_id);
                auto end = std::chrono::steady_clock::now();
                return std::chrono::duration<double, std::milli>(end - start).count();
            });
        }
        
        calibration.set_power_reader([sensor_ptr]() -> double {
            auto p = sensor_ptr->read_power();
            return p.value_or(5.0); // Fallback to 5.0W if neither I2C nor Sysfs works
        });
        
        calibration.set_temp_reader([sensor_ptr]() -> double {
            auto t = sensor_ptr->read_temperature();
            return t.value_or(45.0); 
        });
        
        calibration.set_stress_load_fn([](bool){});
        calibration.calibrate();
        calibration.wait_for_calibration();

        // Plugin was already loaded and activated before inference_manager
        
        auto fsm = std::make_shared<arise::MissionFSM>(std::make_shared<arise::EventBus<arise::FSMEvent>>(), logger, plugin->state_graph());
        auto policy_engine = std::make_shared<arise::PolicyEngine>(contract, calibration.profiles(), calibration.rc_params(), fsm, logger);

        auto inference_bus = std::make_shared<arise::EventBus<arise::InferenceEvent>>();
        auto action_executor = std::make_unique<arise::ActionExecutor>(daemon_bus, inference_bus, logger, policy_engine, inference_manager, telemetry, camera, plugin);
        action_executor->start();

        while (!g_shutdown_requested.load(std::memory_order_relaxed)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }

        action_executor->stop();
#ifdef HAS_OPENCV
        if (camera) camera->stop();
#endif
        telemetry->stop();
        safety->stop();

        logger->log(arise::LogLevel::info, "main", "ARISE edge daemon exiting gracefully");

    } catch (const std::exception& e) {
        logger->log(arise::LogLevel::critical, "main", std::string("Fatal exception: ") + e.what());
        return EXIT_FAILURE;
    }
    int exit_code = g_exit_code.load(std::memory_order_relaxed);
    run_dir = "/run/arise";
    if (const char* env = std::getenv("ARISE_RUN_DIR")) {
        run_dir = env;
    }
    std::error_code ec;
    std::filesystem::create_directories(run_dir, ec);
    std::ofstream exit_file(run_dir + "/last_exit_code");
    if (exit_file.is_open()) {
        exit_file << exit_code << "\n";
    }
    return exit_code;
}
