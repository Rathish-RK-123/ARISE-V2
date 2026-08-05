#pragma once

#include <string>
#include <vector>
#include "arise/core/result.hpp"

namespace arise {

enum class LoadUnit {
    FPS,
    TOKENS_PER_SEC,
    HZ,
    INFERENCES_PER_SEC,
    AUDIO_REALTIME_FACTOR,
    SAMPLES_PER_SEC
};

enum class LeverAction {
    SWITCH_MODEL,
    REDUCE_QUANT,
    SHRINK_CONTEXT_WINDOW,
    REDUCE_FPS,
    REDUCE_RESOLUTION,
    REDUCE_NODE_RATE,
    DROP_SECONDARY_SENSORS,
    REDUCE_BATCH,
    SWITCH_MODEL_TIER,
    EMERGENCY_ALERT
};

// Represents a generic payload for calibration or inference
struct SampleInput {
    std::vector<uint8_t> data;
    std::vector<int64_t> shape;
};

class WorkloadAdapter {
public:
    virtual ~WorkloadAdapter() = default;

    virtual std::string domain_name() const = 0;
    virtual LoadUnit native_load_unit() const = 0;

    // Evaluates the offline quality [0,1] of a specific model variant.
    virtual float measure_offline_quality(const std::string& variant_id) const = 0;

    // Returns the priority-ordered list of levers this adapter supports.
    virtual std::vector<LeverAction> available_levers() const = 0;

    // Applies a lever (e.g. lowering resolution, switching model).
    virtual Result<void> apply_lever(LeverAction action, const std::string& arg = "") = 0;

    // Provides a domain-appropriate sample input for warmup/calibration.
    virtual SampleInput get_calibration_sample() const = 0;
};

} // namespace arise
