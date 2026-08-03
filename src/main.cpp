#include "arise/daemon.hpp"
#include "arise/fsm.hpp"
#include "arise/safety.hpp"

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <memory>

namespace {
    std::atomic<bool> g_shutdown_requested{false};
    std::atomic<int> g_exit_code{EXIT_SUCCESS};
}

extern "C" void arise_signal_handler(int /*sig*/) {
    g_shutdown_requested.store(true, std::memory_order_relaxed);
}

int main() {
    std::signal(SIGINT, arise_signal_handler);
    std::signal(SIGTERM, arise_signal_handler);
    std::signal(SIGQUIT, arise_signal_handler);

    auto daemon = std::make_unique<arise::Daemon>();
    auto logger = daemon->get_logger();

    // Subscribe to daemon shutdown events (from SafetyLayer) to capture exit code
    auto daemon_bus = std::make_shared<arise::EventBus<arise::DaemonEvent>>();
    auto sub = daemon_bus->subscribe([&](arise::DaemonEvent const& event) {
        if (event.type == arise::DaemonEvent::Type::Shutdown) {
            g_exit_code.store(arise::SafetyLayer::EXIT_CODE_SHUTDOWN,
                              std::memory_order_relaxed);
            g_shutdown_requested.store(true, std::memory_order_relaxed);
        }
    });

    // SafetyLayer runs independently — it will call std::exit(100) on thermal trip
    auto safety = std::make_unique<arise::SafetyLayer>(daemon_bus, logger);
    safety->start();

    logger->log(arise::LogLevel::info, "main", "ARISE edge daemon starting");

    // Main loop
    while (!g_shutdown_requested.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    safety->stop();
    logger->log(arise::LogLevel::info, "main", "ARISE edge daemon exiting");

    return g_exit_code.load(std::memory_order_relaxed);
}
