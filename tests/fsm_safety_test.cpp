#include "arise/fsm.hpp"
#include "arise/safety.hpp"
#include "mock_cv_graph.hpp"
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <vector>

using namespace arise;
using namespace std::chrono_literals;

// ---------------------------------------------------------------------------
// Test helpers
// ---------------------------------------------------------------------------

// Controllable fake clock for deterministic dwell-time testing
class FakeClock {
public:
    std::chrono::steady_clock::time_point now() const { return now_; }
    void advance(std::chrono::seconds s) { now_ += s; }

private:
    std::chrono::steady_clock::time_point now_ =
        std::chrono::steady_clock::time_point(0s);
};

struct TransitionRecord {
    FSMState old_state;
    FSMState new_state;
    double temperature;
};

class FSMTestFixture : public ::testing::Test {
protected:
    void SetUp() override {
        bus_ = std::make_shared<EventBus<FSMEvent>>();
        logger_ = std::make_shared<Logger>(LogLevel::trace);

        // Subscribe to capture transitions
        sub_ = bus_->subscribe([this](FSMEvent const& e) {
            if (e.type == FSMEvent::Type::StateChanged) {
                transitions_.push_back({e.old_state, e.new_state,
                                        e.current_temperature});
            }
        });
    }

    std::unique_ptr<MissionFSM> make_fsm() {
        return std::make_unique<MissionFSM>(
            bus_, logger_,
            [this]() { return clock_.now(); },
            arise::tests::get_mock_cv_graph());
    }

    FakeClock clock_;
    std::shared_ptr<EventBus<FSMEvent>> bus_;
    std::shared_ptr<Logger> logger_;
    EventBus<FSMEvent>::Subscription sub_;
    std::vector<TransitionRecord> transitions_;
};

// ===========================================================================
// 1. ESCALATION TESTS (immediate, can skip states)
// ===========================================================================

TEST_F(FSMTestFixture, StartsInNominal) {
    auto fsm = make_fsm();
    EXPECT_EQ(fsm->current_state(), FSMState::NOMINAL);
}

TEST_F(FSMTestFixture, NominalToModelAdapted_AtTWarn) {
    auto fsm = make_fsm();
    fsm->update_temperature(70.0);
    EXPECT_EQ(fsm->current_state(), FSMState::MODEL_ADAPTED);
    ASSERT_EQ(transitions_.size(), 1u);
    EXPECT_EQ(transitions_[0].old_state, FSMState::NOMINAL);
    EXPECT_EQ(transitions_[0].new_state, FSMState::MODEL_ADAPTED);
}

TEST_F(FSMTestFixture, NominalToLightModel_AtTAction) {
    auto fsm = make_fsm();
    fsm->update_temperature(74.0);
    EXPECT_EQ(fsm->current_state(), FSMState::LIGHT_MODEL);
}

TEST_F(FSMTestFixture, NominalToRateReduced_AtTCrit) {
    auto fsm = make_fsm();
    fsm->update_temperature(77.0);
    EXPECT_EQ(fsm->current_state(), FSMState::RATE_REDUCED);
}

TEST_F(FSMTestFixture, NominalToEmergency_AtTHard) {
    auto fsm = make_fsm();
    fsm->update_temperature(80.0);
    EXPECT_EQ(fsm->current_state(), FSMState::EMERGENCY);
}

TEST_F(FSMTestFixture, NominalToShutdown_AtTShutdown) {
    auto fsm = make_fsm();
    fsm->update_temperature(85.0);
    EXPECT_EQ(fsm->current_state(), FSMState::SHUTDOWN);
}

TEST_F(FSMTestFixture, MultiStepEscalation_SkipsIntermediateStates) {
    auto fsm = make_fsm();
    // Jump from NOMINAL directly to EMERGENCY at 80C
    fsm->update_temperature(80.0);
    EXPECT_EQ(fsm->current_state(), FSMState::EMERGENCY);
    ASSERT_EQ(transitions_.size(), 1u);
    EXPECT_EQ(transitions_[0].old_state, FSMState::NOMINAL);
    EXPECT_EQ(transitions_[0].new_state, FSMState::EMERGENCY);
}

TEST_F(FSMTestFixture, EscalationFromModelAdaptedToRateReduced) {
    auto fsm = make_fsm();
    fsm->update_temperature(70.0); // -> MODEL_ADAPTED
    fsm->update_temperature(77.0); // -> RATE_REDUCED (skips LIGHT_MODEL)
    EXPECT_EQ(fsm->current_state(), FSMState::RATE_REDUCED);
    ASSERT_EQ(transitions_.size(), 2u);
}

TEST_F(FSMTestFixture, EscalationFromLightModelToEmergency) {
    auto fsm = make_fsm();
    fsm->update_temperature(74.0); // -> LIGHT_MODEL
    fsm->update_temperature(80.0); // -> EMERGENCY
    EXPECT_EQ(fsm->current_state(), FSMState::EMERGENCY);
}

TEST_F(FSMTestFixture, AnyStateToShutdown_Immediate) {
    auto fsm = make_fsm();
    fsm->update_temperature(74.0); // -> LIGHT_MODEL
    fsm->update_temperature(85.0); // -> SHUTDOWN
    EXPECT_EQ(fsm->current_state(), FSMState::SHUTDOWN);
}

// ===========================================================================
// 2. SHUTDOWN IS TERMINAL
// ===========================================================================

TEST_F(FSMTestFixture, ShutdownIsTerminal_IgnoresAllUpdates) {
    auto fsm = make_fsm();
    fsm->update_temperature(85.0);
    EXPECT_EQ(fsm->current_state(), FSMState::SHUTDOWN);

    auto count_before = transitions_.size();

    // Try to escape SHUTDOWN with any temperature
    fsm->update_temperature(20.0);
    fsm->update_temperature(50.0);
    clock_.advance(std::chrono::seconds(1000));
    fsm->update_temperature(20.0);

    EXPECT_EQ(fsm->current_state(), FSMState::SHUTDOWN);
    EXPECT_EQ(transitions_.size(), count_before); // No new transitions
}

// ===========================================================================
// 3. HYSTERESIS — no transition in dead zones
// ===========================================================================

TEST_F(FSMTestFixture, NoTransitionInHysteresisZone_BetweenSafeAndWarn) {
    auto fsm = make_fsm();
    // Temperature between T_SAFE(65) and T_WARN(70) from NOMINAL: no escalation
    fsm->update_temperature(67.0);
    EXPECT_EQ(fsm->current_state(), FSMState::NOMINAL);
    EXPECT_TRUE(transitions_.empty());
}

TEST_F(FSMTestFixture, StaysInCurrentState_WhenTempBelowNextThreshold) {
    auto fsm = make_fsm();
    fsm->update_temperature(70.0); // -> MODEL_ADAPTED
    // 72C is above T_WARN but below T_ACTION: stay in MODEL_ADAPTED
    fsm->update_temperature(72.0);
    EXPECT_EQ(fsm->current_state(), FSMState::MODEL_ADAPTED);
    ASSERT_EQ(transitions_.size(), 1u); // Only the initial transition
}

// ===========================================================================
// 4. RECOVERY TESTS — dwell time enforcement
// ===========================================================================

TEST_F(FSMTestFixture, RecoveryBlocked_BeforeDwellTime_ModelAdapted) {
    auto fsm = make_fsm();
    fsm->update_temperature(70.0); // -> MODEL_ADAPTED

    // Cool down below T_SAFE immediately — dwell not met
    fsm->update_temperature(60.0);
    EXPECT_EQ(fsm->current_state(), FSMState::MODEL_ADAPTED);

    // Advance 9 seconds (< 10s required)
    clock_.advance(std::chrono::seconds(9));
    fsm->update_temperature(60.0);
    EXPECT_EQ(fsm->current_state(), FSMState::MODEL_ADAPTED);
}

TEST_F(FSMTestFixture, RecoverySucceeds_AfterDwellTime_ModelAdaptedToNominal) {
    auto fsm = make_fsm();
    fsm->update_temperature(70.0); // -> MODEL_ADAPTED

    clock_.advance(std::chrono::seconds(10));
    fsm->update_temperature(60.0); // T < T_SAFE(65), dwell >= 10s
    EXPECT_EQ(fsm->current_state(), FSMState::NOMINAL);
}

TEST_F(FSMTestFixture, RecoveryBlocked_TempNotLowEnough_ModelAdapted) {
    auto fsm = make_fsm();
    fsm->update_temperature(70.0); // -> MODEL_ADAPTED

    clock_.advance(std::chrono::seconds(10));
    // 66C: below T_WARN(70) but NOT below T_SAFE(65) — recovery blocked
    fsm->update_temperature(66.0);
    EXPECT_EQ(fsm->current_state(), FSMState::MODEL_ADAPTED);
}

TEST_F(FSMTestFixture, RecoveryBlocked_BeforeDwellTime_LightModel) {
    auto fsm = make_fsm();
    fsm->update_temperature(74.0); // -> LIGHT_MODEL

    // Cool below T_WARN but before 10s dwell
    clock_.advance(std::chrono::seconds(9));
    fsm->update_temperature(68.0);
    EXPECT_EQ(fsm->current_state(), FSMState::LIGHT_MODEL);
}

TEST_F(FSMTestFixture, RecoverySucceeds_AfterDwellTime_LightModelToModelAdapted) {
    auto fsm = make_fsm();
    fsm->update_temperature(74.0); // -> LIGHT_MODEL

    clock_.advance(std::chrono::seconds(10));
    fsm->update_temperature(68.0); // T < T_WARN(70), dwell >= 10s
    EXPECT_EQ(fsm->current_state(), FSMState::MODEL_ADAPTED);
}

TEST_F(FSMTestFixture, RecoveryBlocked_BeforeDwellTime_RateReduced) {
    auto fsm = make_fsm();
    fsm->update_temperature(77.0); // -> RATE_REDUCED

    clock_.advance(std::chrono::seconds(19));
    fsm->update_temperature(72.0); // T < T_ACTION(74) but dwell < 20s
    EXPECT_EQ(fsm->current_state(), FSMState::RATE_REDUCED);
}

TEST_F(FSMTestFixture, RecoverySucceeds_AfterDwellTime_RateReducedToLightModel) {
    auto fsm = make_fsm();
    fsm->update_temperature(77.0); // -> RATE_REDUCED

    clock_.advance(std::chrono::seconds(20));
    fsm->update_temperature(72.0); // T < T_ACTION(74), dwell >= 20s
    EXPECT_EQ(fsm->current_state(), FSMState::LIGHT_MODEL);
}

TEST_F(FSMTestFixture, RecoveryBlocked_BeforeDwellTime_Emergency) {
    auto fsm = make_fsm();
    fsm->update_temperature(80.0); // -> EMERGENCY

    clock_.advance(std::chrono::seconds(44));
    fsm->update_temperature(75.0); // T < T_CRIT(77) but dwell < 45s
    EXPECT_EQ(fsm->current_state(), FSMState::EMERGENCY);
}

TEST_F(FSMTestFixture, RecoverySucceeds_AfterDwellTime_EmergencyToRateReduced) {
    auto fsm = make_fsm();
    fsm->update_temperature(80.0); // -> EMERGENCY

    clock_.advance(std::chrono::seconds(45));
    fsm->update_temperature(75.0); // T < T_CRIT(77), dwell >= 45s
    EXPECT_EQ(fsm->current_state(), FSMState::RATE_REDUCED);
}

// ===========================================================================
// 5. RECOVERY IS ONE-STEP-AT-A-TIME
// ===========================================================================

TEST_F(FSMTestFixture, RecoveryStepsDownOneLevel_NotMultiple) {
    auto fsm = make_fsm();
    fsm->update_temperature(80.0); // NOMINAL -> EMERGENCY

    // Even with very cool temp and enough dwell, only one step down
    clock_.advance(std::chrono::seconds(45));
    fsm->update_temperature(40.0);
    EXPECT_EQ(fsm->current_state(), FSMState::RATE_REDUCED);

    clock_.advance(std::chrono::seconds(20));
    fsm->update_temperature(40.0);
    EXPECT_EQ(fsm->current_state(), FSMState::LIGHT_MODEL);

    clock_.advance(std::chrono::seconds(10));
    fsm->update_temperature(40.0);
    EXPECT_EQ(fsm->current_state(), FSMState::MODEL_ADAPTED);

    clock_.advance(std::chrono::seconds(10));
    fsm->update_temperature(40.0);
    EXPECT_EQ(fsm->current_state(), FSMState::NOMINAL);
}

TEST_F(FSMTestFixture, FullRecoverySequence_TotalDwellTime_85Seconds) {
    auto fsm = make_fsm();
    fsm->update_temperature(80.0); // -> EMERGENCY
    transitions_.clear();

    // Full recovery: 45 + 20 + 10 + 10 = 85 seconds total minimum
    clock_.advance(std::chrono::seconds(45));
    fsm->update_temperature(40.0); // -> RATE_REDUCED

    clock_.advance(std::chrono::seconds(20));
    fsm->update_temperature(40.0); // -> LIGHT_MODEL

    clock_.advance(std::chrono::seconds(10));
    fsm->update_temperature(40.0); // -> MODEL_ADAPTED

    clock_.advance(std::chrono::seconds(10));
    fsm->update_temperature(40.0); // -> NOMINAL

    EXPECT_EQ(fsm->current_state(), FSMState::NOMINAL);
    ASSERT_EQ(transitions_.size(), 4u);
}

// ===========================================================================
// 6. EVENTS EMITTED FOR EVERY TRANSITION
// ===========================================================================

TEST_F(FSMTestFixture, EventEmitted_ForEveryTransition) {
    auto fsm = make_fsm();

    fsm->update_temperature(74.0); // -> LIGHT_MODEL
    ASSERT_EQ(transitions_.size(), 1u);
    EXPECT_EQ(transitions_[0].old_state, FSMState::NOMINAL);
    EXPECT_EQ(transitions_[0].new_state, FSMState::LIGHT_MODEL);
    EXPECT_DOUBLE_EQ(transitions_[0].temperature, 74.0);

    fsm->update_temperature(80.0); // -> EMERGENCY
    ASSERT_EQ(transitions_.size(), 2u);
    EXPECT_EQ(transitions_[1].old_state, FSMState::LIGHT_MODEL);
    EXPECT_EQ(transitions_[1].new_state, FSMState::EMERGENCY);
}

TEST_F(FSMTestFixture, NoEvent_WhenNoTransition) {
    auto fsm = make_fsm();
    fsm->update_temperature(50.0); // Still NOMINAL
    fsm->update_temperature(55.0); // Still NOMINAL
    EXPECT_TRUE(transitions_.empty());
}

// ===========================================================================
// 7. EDGE CASES — exact boundary values
// ===========================================================================

TEST_F(FSMTestFixture, ExactlyAtTSafe_NoRecovery) {
    auto fsm = make_fsm();
    fsm->update_temperature(70.0); // -> MODEL_ADAPTED
    clock_.advance(std::chrono::seconds(10));
    // T_SAFE is 65.0 — recovery requires T < T_SAFE, not T <= T_SAFE
    fsm->update_temperature(65.0);
    // 65.0 is NOT < 65.0, so recovery should be blocked
    EXPECT_EQ(fsm->current_state(), FSMState::MODEL_ADAPTED);
}

TEST_F(FSMTestFixture, JustBelowTSafe_RecoveryAllowed) {
    auto fsm = make_fsm();
    fsm->update_temperature(70.0); // -> MODEL_ADAPTED
    clock_.advance(std::chrono::seconds(10));
    fsm->update_temperature(64.9);
    EXPECT_EQ(fsm->current_state(), FSMState::NOMINAL);
}

TEST_F(FSMTestFixture, ExactlyAtTWarn_Escalation) {
    auto fsm = make_fsm();
    fsm->update_temperature(70.0);
    EXPECT_EQ(fsm->current_state(), FSMState::MODEL_ADAPTED);
}

TEST_F(FSMTestFixture, JustBelowTWarn_NoEscalation) {
    auto fsm = make_fsm();
    fsm->update_temperature(69.9);
    EXPECT_EQ(fsm->current_state(), FSMState::NOMINAL);
}

// ===========================================================================
// 8. SAFETY LAYER TESTS
// ===========================================================================

class SafetyTestFixture : public ::testing::Test {
protected:
    void SetUp() override {
        bus_ = std::make_shared<EventBus<DaemonEvent>>();
        logger_ = std::make_shared<Logger>(LogLevel::trace);
    }

    std::shared_ptr<EventBus<DaemonEvent>> bus_;
    std::shared_ptr<Logger> logger_;
};

TEST_F(SafetyTestFixture, ForcesShutdown_At85C_EvenWithNoFSM) {
    std::atomic<bool> shutdown_called{false};
    std::atomic<int> shutdown_code{0};
    std::atomic<bool> event_received{false};

    auto sub = bus_->subscribe([&](DaemonEvent const& e) {
        if (e.type == DaemonEvent::Type::Shutdown) {
            event_received.store(true);
        }
    });

    SafetyLayer safety(
        bus_, logger_,
        []() -> double { return 85.0; }, // Always returns 85C
        [&](int code) {
            shutdown_called.store(true);
            shutdown_code.store(code);
        });

    safety.start();
    // Give the monitor thread time to fire
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    safety.stop();

    EXPECT_TRUE(shutdown_called.load());
    EXPECT_EQ(shutdown_code.load(), 100);
    EXPECT_TRUE(event_received.load());
}

TEST_F(SafetyTestFixture, DoesNotShutdown_Below85C) {
    std::atomic<bool> shutdown_called{false};

    SafetyLayer safety(
        bus_, logger_,
        []() -> double { return 84.9; },
        [&](int /*code*/) { shutdown_called.store(true); });

    safety.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    safety.stop();

    EXPECT_FALSE(shutdown_called.load());
}

TEST_F(SafetyTestFixture, ForcesShutdown_WithNullFSM_NullPolicyEngine) {
    // Simulate complete subsystem failure: bus is valid but no subscribers
    // SafetyLayer must still call shutdown_fn_
    auto isolated_bus = std::make_shared<EventBus<DaemonEvent>>();
    // Deliberately do NOT subscribe anything to isolated_bus

    std::atomic<bool> shutdown_called{false};
    std::atomic<int> shutdown_code{0};

    SafetyLayer safety(
        isolated_bus, logger_,
        []() -> double { return 86.0; },
        [&](int code) {
            shutdown_called.store(true);
            shutdown_code.store(code);
        });

    safety.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    safety.stop();

    EXPECT_TRUE(shutdown_called.load());
    EXPECT_EQ(shutdown_code.load(), 100);
}

TEST_F(SafetyTestFixture, ForcesShutdown_WithNullBus) {
    // Even if daemon_bus_ is nullptr, shutdown must still fire
    std::atomic<bool> shutdown_called{false};

    SafetyLayer safety(
        nullptr, logger_,
        []() -> double { return 90.0; },
        [&](int /*code*/) { shutdown_called.store(true); });

    safety.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    safety.stop();

    EXPECT_TRUE(shutdown_called.load());
}

TEST_F(SafetyTestFixture, ExitCode100_IsCorrectValue) {
    EXPECT_EQ(SafetyLayer::EXIT_CODE_SHUTDOWN, 100);
}

TEST_F(SafetyTestFixture, WritesLastExitCodeFileOnShutdown) {
    namespace fs = std::filesystem;
    fs::path temp_run = fs::temp_directory_path() / ("arise_run_test_" + std::to_string(std::rand()));
    setenv("ARISE_RUN_DIR", temp_run.c_str(), 1);

    std::atomic<bool> shutdown_called{false};
    SafetyLayer safety(
        bus_, logger_,
        []() -> double { return 86.0; },
        [&](int /*code*/) { shutdown_called.store(true); });

    safety.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    safety.stop();

    EXPECT_TRUE(shutdown_called.load());
    fs::path exit_file = temp_run / "last_exit_code";
    EXPECT_TRUE(fs::exists(exit_file));

    std::ifstream f(exit_file);
    int code = 0;
    f >> code;
    EXPECT_EQ(code, 100);

    unsetenv("ARISE_RUN_DIR");
    fs::remove_all(temp_run);
}

TEST_F(SafetyTestFixture, UsesUniversalSensorProviderDiscovery) {
    // Set up a mock sysfs directory with thermal_zone1 containing 86C
    namespace fs = std::filesystem;
    fs::path test_root = fs::temp_directory_path() / ("arise_safety_test_" + std::to_string(std::rand()));
    fs::create_directories(test_root / "class/thermal/thermal_zone1");

    std::ofstream type_f(test_root / "class/thermal/thermal_zone1/type");
    type_f << "x86_pkg_temp\n";
    type_f.close();

    std::ofstream temp_f(test_root / "class/thermal/thermal_zone1/temp");
    temp_f << "86000\n"; // 86.0C
    temp_f.close();

    auto provider = std::make_unique<sensors::UniversalSensorProvider>();
    provider->set_sysfs_root(test_root.string());

    std::atomic<bool> shutdown_called{false};
    std::atomic<int> shutdown_code{0};

    SafetyLayer safety(bus_, logger_, std::move(provider));
    auto temp = safety.read_temperature_sysfs();
    EXPECT_DOUBLE_EQ(temp, 86.0);

    fs::remove_all(test_root);
}

// ---------------------------------------------------------------------------
// Safety Semantics Tests (Case A vs Case B)
// ---------------------------------------------------------------------------

class MockTestSensorProvider : public sensors::ISensorProvider {
public:
    MockTestSensorProvider(bool has_sensor, std::vector<std::optional<double>> read_sequence)
        : has_sensor_(has_sensor), read_sequence_(std::move(read_sequence)) {}

    bool has_temperature_sensor() const override {
        return has_sensor_;
    }

    std::optional<double> read_temperature() override {
        if (read_sequence_.empty()) return std::nullopt;
        auto val = read_sequence_[read_idx_];
        if (read_idx_ + 1 < read_sequence_.size()) {
            read_idx_++;
        }
        return val;
    }

    std::optional<double> read_power() override { return std::nullopt; }
    std::optional<double> read_cpu_freq() override { return std::nullopt; }
    std::optional<bool> read_throttle_status() override { return std::nullopt; }
    std::string get_metadata() const override { return "MockTestSensorProvider"; }

private:
    bool has_sensor_;
    std::vector<std::optional<double>> read_sequence_;
    size_t read_idx_{0};
};

TEST_F(SafetyTestFixture, ZeroSensorEnvironment_NoShutdown) {
    // Case A: No thermal sensor discovered (container, VM, workstation)
    std::atomic<bool> shutdown_called{false};
    std::unique_ptr<sensors::ISensorProvider> provider = std::make_unique<MockTestSensorProvider>(false, std::vector<std::optional<double>>{});

    SafetyLayer safety(
        bus_, logger_,
        std::move(provider),
        [&](int /*code*/) { shutdown_called.store(true); });

    safety.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    safety.stop();

    EXPECT_FALSE(shutdown_called.load());
}

TEST_F(SafetyTestFixture, DiscoveredSensorReadFailure_TriggersShutdown) {
    // Case B: Thermal sensor WAS discovered, initial read ok, later read fails
    std::atomic<bool> shutdown_called{false};
    std::atomic<int> shutdown_code{0};

    // Sequence: 45.0C initially, then read failure (nullopt)
    std::vector<std::optional<double>> sequence = { 45.0, std::nullopt };
    std::unique_ptr<sensors::ISensorProvider> provider = std::make_unique<MockTestSensorProvider>(true, sequence);

    SafetyLayer safety(
        bus_, logger_,
        std::move(provider),
        [&](int code) {
            shutdown_called.store(true);
            shutdown_code.store(code);
        });

    safety.start();
    // Allow monitor loop to run first tick (45.0C), then second tick (read failure -> T_SHUTDOWN)
    std::this_thread::sleep_for(std::chrono::milliseconds(2200));
    safety.stop();

    EXPECT_TRUE(shutdown_called.load());
    EXPECT_EQ(shutdown_code.load(), 100);
}

TEST_F(SafetyTestFixture, NormalSensorReading_NoShutdown) {
    // Continuous normal sensor reading: 50.0C (below T_SHUTDOWN=85.0C)
    std::atomic<bool> shutdown_called{false};

    std::vector<std::optional<double>> sequence = { 50.0 };
    std::unique_ptr<sensors::ISensorProvider> provider = std::make_unique<MockTestSensorProvider>(true, sequence);

    SafetyLayer safety(
        bus_, logger_,
        std::move(provider),
        [&](int /*code*/) { shutdown_called.store(true); });

    safety.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    EXPECT_FALSE(shutdown_called.load());
}

TEST_F(SafetyTestFixture, JThreadCleanShutdown) {
    // Verifies that std::jthread + std::stop_token joins cleanly on stop/destruction without hangs or leaks
    std::atomic<bool> shutdown_called{false};
    std::vector<std::optional<double>> sequence = { 40.0 };
    std::unique_ptr<sensors::ISensorProvider> provider = std::make_unique<MockTestSensorProvider>(true, sequence);

    {
        SafetyLayer safety(
            bus_, logger_,
            std::move(provider),
            [&](int /*code*/) { shutdown_called.store(true); });

        safety.start();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        safety.stop(); // Explicit stop calling request_stop() and join()
    }

    EXPECT_FALSE(shutdown_called.load());
}
