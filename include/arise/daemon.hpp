#pragma once

#include "arise/phase1.hpp"
#include <atomic>
#include <csignal>
#include <memory>
#include <thread>

namespace arise {

// Forward declarations for future subsystems
class MissionFSM;
class SafetyLayer;

struct DaemonEvent {
    enum class Type {
        Start,
        Stop,
        FatalError,
        Shutdown,
        CalibrationComplete,
        WorkloadUnavailable  // recovery gave up; release the workload, keep the daemon
    };
    Type type;
};

class Daemon {
public:
    Daemon() 
        : logger_(std::make_shared<Logger>(LogLevel::info)),
          event_bus_(std::make_shared<EventBus<DaemonEvent>>()) 
    {
    }

    void run() {
        logger_->log(LogLevel::info, "Daemon", "ARISE edge daemon starting up");
        running_ = true;
        
        while (running_) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        
        logger_->log(LogLevel::info, "Daemon", "ARISE edge daemon shutting down");
    }

    void request_stop() {
        running_ = false;
    }

    std::shared_ptr<Logger> get_logger() const { return logger_; }
    std::shared_ptr<EventBus<DaemonEvent>> get_event_bus() const { return event_bus_; }

private:
    std::shared_ptr<Logger> logger_;
    std::shared_ptr<EventBus<DaemonEvent>> event_bus_;
    std::atomic<bool> running_{false};
};

} // namespace arise
