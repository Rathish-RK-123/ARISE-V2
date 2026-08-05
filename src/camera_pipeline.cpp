#include "arise/camera_pipeline.hpp"

namespace arise {

CameraPipeline::CameraPipeline(std::shared_ptr<Logger> logger, int width, int height)
    : logger_(std::move(logger)), width_(width), height_(height) {}

CameraPipeline::~CameraPipeline() {
    stop();
}

Result<void> CameraPipeline::initialize(int device_id) {
    try {
        cap_.open(device_id);
        if (!cap_.isOpened()) {
            return Error(ErrorCode::io_failure, "Failed to open camera device " + std::to_string(device_id));
        }
        cap_.set(cv::CAP_PROP_FRAME_WIDTH, width_);
        cap_.set(cv::CAP_PROP_FRAME_HEIGHT, height_);
        return {};
    } catch (const cv::Exception& e) {
        return Error(ErrorCode::io_failure, std::string("OpenCV exception: ") + e.what());
    } catch (const std::exception& e) {
        return Error(ErrorCode::io_failure, std::string("Standard exception: ") + e.what());
    }
}

void CameraPipeline::set_resolution(int width, int height) {
    std::lock_guard<std::mutex> lock(frame_mutex_);
    width_ = width;
    height_ = height;
}

void CameraPipeline::start() {
    if (running_.exchange(true)) return;
    logger_->log(LogLevel::info, "CameraPipeline", "Starting capture loop");
    capture_thread_ = std::jthread(&CameraPipeline::capture_loop, this);
}

void CameraPipeline::stop() {
    if (running_.exchange(false)) {
        if (capture_thread_.joinable()) {
            capture_thread_.request_stop();
            capture_thread_.join();
        }
        if (cap_.isOpened()) {
            cap_.release();
        }
        logger_->log(LogLevel::info, "CameraPipeline", "Stopped capture loop");
    }
}

void CameraPipeline::capture_loop(std::stop_token stoken) {
    try {
        cv::Mat frame;
        while (!stoken.stop_requested()) {
            if (cap_.read(frame) && !frame.empty()) {
                int target_w, target_h;
                {
                    std::lock_guard<std::mutex> lock(frame_mutex_);
                    target_w = width_;
                    target_h = height_;
                }
                cv::Mat resized, rgb;
                cv::resize(frame, resized, cv::Size(target_w, target_h));
                cv::cvtColor(resized, rgb, cv::COLOR_BGR2RGB);
                
                std::lock_guard<std::mutex> lock(frame_mutex_);
                latest_frame_ = rgb.clone();
            }
        }
    } catch (const std::exception& e) {
        logger_->log(LogLevel::error, "CameraPipeline", std::string("Exception in capture loop: ") + e.what());
    } catch (...) {
        logger_->log(LogLevel::error, "CameraPipeline", "Unknown exception in capture loop");
    }
}

Result<std::vector<float>> CameraPipeline::get_latest_frame_normalized() {
    cv::Mat frame;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        if (latest_frame_.empty()) {
            return Error(ErrorCode::not_found, "No frame available");
        }
        frame = latest_frame_.clone();
    }
    
    try {
        frame.convertTo(frame, CV_32FC3, 1.0 / 255.0);
        std::vector<float> data;
        if (frame.isContinuous()) {
            data.assign((float*)frame.datastart, (float*)frame.dataend);
        } else {
            for (int i = 0; i < frame.rows; ++i) {
                data.insert(data.end(), frame.ptr<float>(i), frame.ptr<float>(i) + frame.cols * frame.channels());
            }
        }
        return data;
    } catch (const cv::Exception& e) {
        return Error(ErrorCode::io_failure, std::string("OpenCV exception during normalization: ") + e.what());
    } catch (const std::exception& e) {
        return Error(ErrorCode::io_failure, std::string("Standard exception during normalization: ") + e.what());
    }
}

} // namespace arise
