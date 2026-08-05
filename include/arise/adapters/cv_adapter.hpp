#pragma once
#include "arise/workload_adapter.hpp"
#include "arise/backend/inference_manager.hpp"
#include <chrono>

namespace arise {

class CVDetectionAdapter : public WorkloadAdapter {
public:
    CVDetectionAdapter(std::shared_ptr<backend::InferenceManager> inference_manager)
        : inference_manager_(std::move(inference_manager)) {}

    std::string domain_name() const override { return "Computer Vision"; }
    LoadUnit native_load_unit() const override { return LoadUnit::FPS; }

    float measure_offline_quality(const std::string& variant_id) const override {
        // Stub: mapping variant to its mAP
        return 0.8f; 
    }

    std::vector<LeverAction> available_levers() const override {
        return {
            LeverAction::SWITCH_MODEL,
            LeverAction::REDUCE_FPS,
            LeverAction::REDUCE_RESOLUTION,
            LeverAction::EMERGENCY_ALERT
        };
    }

    Result<void> apply_lever(LeverAction action, const std::string& arg = "") override {
        if (action == LeverAction::SWITCH_MODEL && !arg.empty()) {
            return inference_manager_->switch_model(arg);
        }
        return {};
    }

    SampleInput get_calibration_sample() const override {
        SampleInput sample;
        sample.data.resize(640 * 640 * 3, 128); // dummy image
        sample.shape = {1, 640, 640, 3};
        return sample;
    }

private:
    std::shared_ptr<backend::InferenceManager> inference_manager_;
};

} // namespace arise
