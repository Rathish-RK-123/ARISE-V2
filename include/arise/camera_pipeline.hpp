#pragma once
#include "arise/core/result.hpp"
#include "arise/core/logger.hpp"
#include <opencv2/opencv.hpp>
#include <thread>
#include <atomic>
#include <mutex>
#include <vector>

namespace arise {

class CameraPipeline {
public:
    CameraPipeline(std::shared_ptr<Logger> logger, int width = 640, int height = 640);
    ~CameraPipeline();

    Result<void> initialize(int device_id = 0);
    void start();
    void stop();

    Result<std::vector<float>> get_latest_frame_normalized();
    void set_resolution(int width, int height);

private:
    void capture_loop(std::stop_token stoken);

    std::shared_ptr<Logger> logger_;
    int width_;
    int height_;
    cv::VideoCapture cap_;
    
    std::jthread capture_thread_;
    std::atomic<bool> running_{false};
    
    std::mutex frame_mutex_;
    cv::Mat latest_frame_;
};

} // namespace arise
