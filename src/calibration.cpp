#include "arise/calibration.hpp"
#include "arise/core/sqlite_handle.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <thread>

namespace arise {

CalibrationModule::CalibrationModule(const QoSContract& contract,
                                     std::shared_ptr<Logger> logger,
                                     std::shared_ptr<EventBus<DaemonEvent>> daemon_bus)
    : contract_(contract), logger_(std::move(logger)), daemon_bus_(std::move(daemon_bus)) {}

CalibrationModule::~CalibrationModule() {
    if (calibration_thread_.joinable()) {
        calibration_thread_.request_stop();
        calibration_thread_.join();
    }
}

void CalibrationModule::set_inference_fn(const std::string& model_id, InferenceFn fn) {
    inference_fns_[model_id] = std::move(fn);
}

void CalibrationModule::set_power_reader(PowerReadFn fn) {
    power_reader_ = std::move(fn);
}

void CalibrationModule::set_temp_reader(TempReadFn fn) {
    temp_reader_ = std::move(fn);
}

void CalibrationModule::set_switch_fn(const std::string& model_id, SwitchFn fn) {
    switch_fns_[model_id] = std::move(fn);
}

void CalibrationModule::set_stress_load_fn(StressLoadFn fn) {
    stress_load_fn_ = std::move(fn);
}

void CalibrationModule::calibrate() {
    logger_->log(LogLevel::info, "CalibrationModule", "Starting calibration phase asynchronously");

    calibration_thread_ = std::jthread([this]() {
        try {
            // Phase 1: Calibrate each model
            for (const auto& model : contract_.models) {
                if (cancelled()) break;
                calibrate_model(model);
            }

            // Phase 2: Fit RC thermal model
            if (!cancelled()) calibrate_thermal_model();

            // Phase 3: Validate and apply infeasible policy if needed
            if (!cancelled()) apply_infeasible_policy();

            logger_->log(LogLevel::info, "CalibrationModule", cancelled() ? "Calibration cancelled" : "Calibration complete");
        } catch (const Error& e) {
            logger_->log(LogLevel::critical, "CalibrationModule", std::string("Calibration fatal error: ") + e.what());
            if (daemon_bus_) {
                daemon_bus_->publish({DaemonEvent::Type::FatalError});
            }
        } catch (const std::exception& e) {
            logger_->log(LogLevel::critical, "CalibrationModule", std::string("Calibration standard exception: ") + e.what());
            if (daemon_bus_) {
                daemon_bus_->publish({DaemonEvent::Type::FatalError});
            }
        } catch (...) {
            logger_->log(LogLevel::critical, "CalibrationModule", "Calibration unknown exception");
            if (daemon_bus_) {
                daemon_bus_->publish({DaemonEvent::Type::FatalError});
            }
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            is_done_ = true;
        }
        cv_.notify_all();

        if (daemon_bus_) {
            daemon_bus_->publish({DaemonEvent::Type::CalibrationComplete});
        }
    });
}

void CalibrationModule::wait_for_calibration() const {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [this]() { return is_done_; });
}

bool CalibrationModule::wait_for_calibration_for(std::chrono::milliseconds timeout) const {
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, timeout, [this]() { return is_done_; });
}

void CalibrationModule::cancel() { cancel_requested_.store(true); }

void CalibrationModule::calibrate_model(const ModelSpec& model) {
    auto infer_it = inference_fns_.find(model.id);
    if (infer_it == inference_fns_.end()) {
        throw Error(ErrorCode::not_found,
                    "No inference function registered for model: " + model.id);
    }
    auto& infer_fn = infer_it->second;

    logger_->log(LogLevel::info, "CalibrationModule",
                 "Calibrating model: " + model.id);

    // Warm-up phase: n_warmup inferences (spec §5.1.2)
    for (int i = 0; i < contract_.calibration.n_warmup && !cancelled(); ++i) {
        infer_fn();
    }

    // Measurement phase: n_measure inferences
    std::vector<double> latencies;
    std::vector<double> power_readings;
    latencies.reserve(static_cast<std::size_t>(contract_.calibration.n_measure));
    power_readings.reserve(static_cast<std::size_t>(contract_.calibration.n_measure));

    for (int i = 0; i < contract_.calibration.n_measure && !cancelled(); ++i) {
        double latency_ms = infer_fn();
        latencies.push_back(latency_ms);

        if (power_reader_) {
            const double watts = power_reader_();
            if (std::isfinite(watts)) power_readings.push_back(watts);
        }
    }

    if (cancelled() || latencies.empty()) return;

    // Compute statistics
    std::sort(latencies.begin(), latencies.end());
    double mean_latency = std::accumulate(latencies.begin(), latencies.end(), 0.0) /
                          static_cast<double>(latencies.size());

    auto percentile = [&](double p) -> double {
        auto n = latencies.size();
        auto idx = static_cast<std::size_t>(std::ceil(p / 100.0 * static_cast<double>(n))) - 1;
        return latencies[std::min(idx, n - 1)];
    };

    ModelProfile profile;
    profile.model_id = model.id;
    profile.fps = 1000.0 / mean_latency;
    profile.latency_p50_ms = percentile(50);
    profile.latency_p95_ms = percentile(95);
    profile.latency_p99_ms = percentile(99);

    // Power statistics
    if (!power_readings.empty()) {
        std::sort(power_readings.begin(), power_readings.end());
        profile.power_w_mean = std::accumulate(power_readings.begin(), power_readings.end(), 0.0) /
                               static_cast<double>(power_readings.size());
        auto pidx = static_cast<std::size_t>(
            std::ceil(0.95 * static_cast<double>(power_readings.size()))) - 1;
        profile.power_w_p95 = power_readings[std::min(pidx, power_readings.size() - 1)];
    } else {
        profile.power_w_mean = 0.0;
        profile.power_w_p95 = 0.0;
    }

    // Measure switch latency
    auto switch_it = switch_fns_.find(model.id);
    if (switch_it != switch_fns_.end()) {
        profile.switch_latency_us = switch_it->second();
    } else {
        profile.switch_latency_us = 0.0;
    }

    logger_->log(LogLevel::info, "CalibrationModule",
                 model.id + ": FPS=" + std::to_string(profile.fps) +
                 " P99=" + std::to_string(profile.latency_p99_ms) + "ms" +
                 " Power=" + std::to_string(profile.power_w_mean) + "W");

    profiles_.push_back(std::move(profile));
}

void CalibrationModule::calibrate_thermal_model() {
    if (!temp_reader_ || !stress_load_fn_) {
        logger_->log(LogLevel::warning, "CalibrationModule",
                     "Skipping thermal model calibration: no temp_reader or stress_load_fn");
        rc_params_ = {0.95, 0.002, 1.25}; // Conservative defaults
        return;
    }

    logger_->log(LogLevel::info, "CalibrationModule",
                 "Starting 5-minute thermal step-load test for RC model fit");

    double dt = 0.2; // 200ms sampling interval (spec §6.3)
    int total_samples = contract_.calibration.thermal_test_duration_s * 5; // 5 samples/sec

    std::vector<double> temps;
    std::vector<double> powers;
    temps.reserve(static_cast<std::size_t>(total_samples));
    powers.reserve(static_cast<std::size_t>(total_samples));

    // Record baseline temperature for 10 seconds
    for (int i = 0; i < 50 && !cancelled(); ++i) {
        temps.push_back(temp_reader_());
        powers.push_back(power_reader_ ? power_reader_() : 0.0);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    // Apply stress load
    stress_load_fn_(true);

    // Record under load for remainder
    for (int i = 50; i < total_samples && !cancelled(); ++i) {
        temps.push_back(temp_reader_());
        powers.push_back(power_reader_ ? power_reader_() : 0.0);
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    // Stop stress load
    stress_load_fn_(false);

    if (cancelled()) return;

    // Fit RC parameters
    rc_params_ = fit_rc_params(temps, powers, dt);

    logger_->log(LogLevel::info, "CalibrationModule",
                 "RC params: a=" + std::to_string(rc_params_.a) +
                 " b=" + std::to_string(rc_params_.b) +
                 " c=" + std::to_string(rc_params_.c));
}

RCParams CalibrationModule::fit_rc_params(const std::vector<double>& temps,
                                           const std::vector<double>& powers,
                                           double /*dt*/) const {
    // Ordinary least squares fit for T(k+1) = a*T(k) + b*P(k) + c
    // Build system: [T(k), P(k), 1] * [a, b, c]^T = T(k+1)
    // Using normal equations: (X^T X) * theta = X^T y

    if (temps.size() < 10) {
        logger_->log(LogLevel::warning, "CalibrationModule",
                     "Insufficient data for RC fit, using defaults");
        return {0.95, 0.002, 1.25};
    }

    std::size_t n = temps.size() - 1;

    // Compute sums for normal equations (3x3 system)
    double sum_tt = 0, sum_tp = 0, sum_t = 0;
    double sum_pp = 0, sum_p = 0;
    double sum_ty = 0, sum_py = 0, sum_y = 0;

    for (std::size_t k = 0; k < n; ++k) {
        double tk = temps[k];
        double pk = powers[k];
        double tk1 = temps[k + 1];

        sum_tt += tk * tk;
        sum_tp += tk * pk;
        sum_t  += tk;
        sum_pp += pk * pk;
        sum_p  += pk;
        sum_ty += tk * tk1;
        sum_py += pk * tk1;
        sum_y  += tk1;
    }

    double dn = static_cast<double>(n);

    // Solve 3x3 system via Cramer's rule
    // | sum_tt  sum_tp  sum_t  |   | a |   | sum_ty |
    // | sum_tp  sum_pp  sum_p  | * | b | = | sum_py |
    // | sum_t   sum_p   dn     |   | c |   | sum_y  |

    double det = sum_tt * (sum_pp * dn - sum_p * sum_p)
               - sum_tp * (sum_tp * dn - sum_p * sum_t)
               + sum_t  * (sum_tp * sum_p - sum_pp * sum_t);

    if (std::abs(det) < 1e-12) {
        logger_->log(LogLevel::warning, "CalibrationModule",
                     "Singular matrix in RC fit, using defaults");
        return {0.95, 0.002, 1.25};
    }

    double a = (sum_ty * (sum_pp * dn - sum_p * sum_p)
              - sum_tp * (sum_py * dn - sum_p * sum_y)
              + sum_t  * (sum_py * sum_p - sum_pp * sum_y)) / det;

    double b = (sum_tt * (sum_py * dn - sum_p * sum_y)
              - sum_ty * (sum_tp * dn - sum_p * sum_t)
              + sum_t  * (sum_tp * sum_y - sum_py * sum_t)) / det;

    double c = (sum_tt * (sum_pp * sum_y - sum_py * sum_p)
              - sum_tp * (sum_tp * sum_y - sum_py * sum_t)
              + sum_ty * (sum_tp * sum_p - sum_pp * sum_t)) / det;

    // Sanity check: a should be in (0, 1) for stable thermal dynamics
    if (a <= 0.0 || a >= 1.0) {
        logger_->log(LogLevel::warning, "CalibrationModule",
                     "RC param 'a' out of physical range: " + std::to_string(a));
    }

    return {a, b, c};
}

std::vector<CalibrationViolation> CalibrationModule::validate_against_contract() const {
    std::vector<CalibrationViolation> violations;

    for (const auto& profile : profiles_) {
        CalibrationViolation v;
        v.model_id = profile.model_id;

        if (profile.fps < contract_.constraints.min_rate) {
            v.violations.push_back(
                "FPS " + std::to_string(profile.fps) + " < min_rate " +
                std::to_string(contract_.constraints.min_rate));
        }
        if (profile.latency_p99_ms > contract_.constraints.max_latency_p99_ms) {
            v.violations.push_back(
                "P99 latency " + std::to_string(profile.latency_p99_ms) +
                "ms > max " + std::to_string(contract_.constraints.max_latency_p99_ms) + "ms");
        }
        if (profile.power_w_mean > contract_.constraints.max_power_w) {
            v.violations.push_back(
                "Power " + std::to_string(profile.power_w_mean) +
                "W > max " + std::to_string(contract_.constraints.max_power_w) + "W");
        }

        if (!v.violations.empty()) {
            violations.push_back(std::move(v));
        }
    }

    return violations;
}

void CalibrationModule::apply_infeasible_policy() {
    auto violations = validate_against_contract();

    if (violations.size() == profiles_.size() && !profiles_.empty()) {
        // ALL models violate constraints
        switch (contract_.infeasible_policy) {
            case InfeasiblePolicy::WarnAndUseLightest:
                logger_->log(LogLevel::warning, "CalibrationModule",
                             "All models violate contract constraints. "
                             "Using lightest model per contract_infeasible_policy.");
                break;
            case InfeasiblePolicy::RefuseStart:
                throw Error(ErrorCode::parse_failure,
                            "Contract infeasible: all models violate constraints. "
                            "Policy: refuse_start.");
            case InfeasiblePolicy::DegradeGracefully:
                logger_->log(LogLevel::warning, "CalibrationModule",
                             "All models violate contract constraints. "
                             "Degrading gracefully.");
                break;
        }
    } else if (!violations.empty()) {
        for (const auto& v : violations) {
            for (const auto& msg : v.violations) {
                logger_->log(LogLevel::warning, "CalibrationModule",
                             "Model " + v.model_id + ": " + msg);
            }
        }
    }
}

void CalibrationModule::persist_to_sqlite(const std::string& db_path) const {
    sqlite3* raw_db = nullptr;
    int rc = sqlite3_open(db_path.c_str(), &raw_db);
    sqlite::DbHandle db(raw_db);
    if (rc != SQLITE_OK) {
        throw Error(ErrorCode::io_failure,
                    "Cannot open SQLite database: " + std::string(sqlite3_errmsg(db.get())));
    }

    // Create tables (SDD §8.2 schema)
    const char* create_profiles_sql = R"(
        CREATE TABLE IF NOT EXISTS model_profiles (
            model_id TEXT PRIMARY KEY,
            fps REAL NOT NULL,
            latency_p50_ms REAL NOT NULL,
            latency_p95_ms REAL NOT NULL,
            latency_p99_ms REAL NOT NULL,
            power_w_mean REAL NOT NULL,
            power_w_p95 REAL NOT NULL,
            switch_latency_us REAL NOT NULL,
            calibrated_at TEXT NOT NULL DEFAULT (datetime('now'))
        );
    )";

    const char* create_rc_sql = R"(
        CREATE TABLE IF NOT EXISTS rc_params (
            id INTEGER PRIMARY KEY CHECK (id = 1),
            a REAL NOT NULL,
            b REAL NOT NULL,
            c REAL NOT NULL,
            calibrated_at TEXT NOT NULL DEFAULT (datetime('now'))
        );
    )";

    char* err_msg = nullptr;
    rc = sqlite3_exec(db.get(), create_profiles_sql, nullptr, nullptr, &err_msg);
    if (rc != SQLITE_OK) {
        std::string err(err_msg);
        sqlite3_free(err_msg);
        throw Error(ErrorCode::io_failure, "Failed to create model_profiles table: " + err);
    }

    rc = sqlite3_exec(db.get(), create_rc_sql, nullptr, nullptr, &err_msg);
    if (rc != SQLITE_OK) {
        std::string err(err_msg);
        sqlite3_free(err_msg);
        throw Error(ErrorCode::io_failure, "Failed to create rc_params table: " + err);
    }

    rc = sqlite3_exec(db.get(), "BEGIN TRANSACTION;", nullptr, nullptr, &err_msg);
    if (rc != SQLITE_OK) {
        std::string err(err_msg);
        sqlite3_free(err_msg);
        throw Error(ErrorCode::io_failure, "Failed to begin transaction: " + err);
    }

    // Insert model profiles (upsert)
    const char* insert_profile_sql = R"(
        INSERT OR REPLACE INTO model_profiles
        (model_id, fps, latency_p50_ms, latency_p95_ms, latency_p99_ms,
         power_w_mean, power_w_p95, switch_latency_us)
        VALUES (?, ?, ?, ?, ?, ?, ?, ?);
    )";

    sqlite3_stmt* raw_stmt = nullptr;
    rc = sqlite3_prepare_v2(db.get(), insert_profile_sql, -1, &raw_stmt, nullptr);
    sqlite::StmtHandle stmt(raw_stmt);
    if (rc != SQLITE_OK) {
        throw Error(ErrorCode::io_failure, "Failed to prepare insert statement");
    }

    for (const auto& profile : profiles_) {
        sqlite3_bind_text(stmt.get(), 1, profile.model_id.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_double(stmt.get(), 2, profile.fps);
        sqlite3_bind_double(stmt.get(), 3, profile.latency_p50_ms);
        sqlite3_bind_double(stmt.get(), 4, profile.latency_p95_ms);
        sqlite3_bind_double(stmt.get(), 5, profile.latency_p99_ms);
        sqlite3_bind_double(stmt.get(), 6, profile.power_w_mean);
        sqlite3_bind_double(stmt.get(), 7, profile.power_w_p95);
        sqlite3_bind_double(stmt.get(), 8, profile.switch_latency_us);

        rc = sqlite3_step(stmt.get());
        if (rc != SQLITE_DONE) {
            throw Error(ErrorCode::io_failure,
                        "Failed to insert profile for model: " + profile.model_id);
        }
        sqlite3_reset(stmt.get());
    }
    stmt.reset();

    // Insert RC params (upsert)
    const char* insert_rc_sql = R"(
        INSERT OR REPLACE INTO rc_params (id, a, b, c) VALUES (1, ?, ?, ?);
    )";

    rc = sqlite3_prepare_v2(db.get(), insert_rc_sql, -1, &raw_stmt, nullptr);
    stmt.reset(raw_stmt);
    if (rc != SQLITE_OK) {
        throw Error(ErrorCode::io_failure, "Failed to prepare RC params insert");
    }

    sqlite3_bind_double(stmt.get(), 1, rc_params_.a);
    sqlite3_bind_double(stmt.get(), 2, rc_params_.b);
    sqlite3_bind_double(stmt.get(), 3, rc_params_.c);

    rc = sqlite3_step(stmt.get());
    if (rc != SQLITE_DONE) {
        throw Error(ErrorCode::io_failure, "Failed to insert RC params");
    }
    stmt.reset();

    rc = sqlite3_exec(db.get(), "COMMIT;", nullptr, nullptr, &err_msg);
    if (rc != SQLITE_OK) {
        std::string err(err_msg);
        sqlite3_free(err_msg);
        throw Error(ErrorCode::io_failure, "Failed to commit transaction: " + err);
    }

    logger_->log(LogLevel::info, "CalibrationModule",
                 "Calibration data persisted to: " + db_path);
}

} // namespace arise
