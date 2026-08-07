#include "arise/backend/inference_manager.hpp"
#include "arise/backend/backend_interface.hpp"
#include "arise/backend/llama_engine.hpp"
#include "arise/contract.hpp"
#include "arise/phase1.hpp"

#include <gtest/gtest.h>
#include <gmock/gmock.h>
#include <memory>
#include <chrono>
#include <thread>
#include <atomic>

using namespace arise;
using namespace arise::backend;
using ::testing::_;
using ::testing::Return;
using ::testing::NiceMock;

namespace {

class MockModelHandle : public IModelHandle {
public:
    MockModelHandle(std::string id) : id_(std::move(id)) {}
    const std::string& get_id() const override { return id_; }
private:
    std::string id_;
};

class MockBackendEngine : public IBackendEngine {
public:
    MOCK_METHOD(Result<std::unique_ptr<IModelHandle>>, load_model, (const std::string&, const std::string&), (override));
    MOCK_METHOD(BackendCapabilities, get_capabilities, (), (const, override));
    MOCK_METHOD(Result<uint64_t>, submit, (InferenceRequest), (override));
    MOCK_METHOD(Result<InferenceStatus>, poll, (uint64_t), (override));
    MOCK_METHOD(Result<InferenceResult>, wait, (uint64_t, std::chrono::milliseconds), (override));
    MOCK_METHOD(Result<void>, cancel, (uint64_t), (override));
    MOCK_METHOD(Result<InferenceResult>, get_result, (uint64_t), (override));
};

} // namespace

class InferenceManagerTest : public ::testing::Test {
protected:
    void SetUp() override {
        logger_ = std::make_shared<Logger>(LogLevel::info);
        mock_engine_ = std::make_shared<NiceMock<MockBackendEngine>>();
        manager_ = std::make_unique<InferenceManager>(mock_engine_, logger_);

        // Setup a dummy contract
        contract_.models.push_back({
            "heavy", "heavy.tflite", "tflite", 0.5, {1, 224, 224, 3}
        });
        contract_.models.push_back({
            "light", "light.tflite", "tflite", 0.4, {1, 112, 112, 3}
        });
    }

    std::shared_ptr<Logger> logger_;
    std::shared_ptr<NiceMock<MockBackendEngine>> mock_engine_;
    std::unique_ptr<InferenceManager> manager_;
    QoSContract contract_;
};

TEST_F(InferenceManagerTest, InitializesAndPreloadsModels) {
    EXPECT_CALL(*mock_engine_, load_model("heavy", "heavy.tflite"))
        .WillOnce([](const std::string& id, const std::string&) -> Result<std::unique_ptr<IModelHandle>> {
            std::unique_ptr<IModelHandle> ptr = std::make_unique<MockModelHandle>(id);
            return Result<std::unique_ptr<IModelHandle>>(std::move(ptr));
        });

    EXPECT_CALL(*mock_engine_, load_model("light", "light.tflite"))
        .WillOnce([](const std::string& id, const std::string&) -> Result<std::unique_ptr<IModelHandle>> {
            std::unique_ptr<IModelHandle> ptr = std::make_unique<MockModelHandle>(id);
            return Result<std::unique_ptr<IModelHandle>>(std::move(ptr));
        });

    auto res = manager_->initialize(contract_);
    EXPECT_TRUE(bool(res));
    EXPECT_EQ(manager_->get_active_model_id(), "heavy"); // Defaults to first
}

TEST_F(InferenceManagerTest, O1ContextSwitchingIsFast) {
    ON_CALL(*mock_engine_, load_model(_, _))
        .WillByDefault([](const std::string& id, const std::string&) -> Result<std::unique_ptr<IModelHandle>> {
            std::unique_ptr<IModelHandle> ptr = std::make_unique<MockModelHandle>(id);
            return Result<std::unique_ptr<IModelHandle>>(std::move(ptr));
        });
    manager_->initialize(contract_);

    auto start = std::chrono::high_resolution_clock::now();
    
    // Perform 100,000 context switches
    for (int i = 0; i < 50000; ++i) {
        manager_->switch_model("light");
        manager_->switch_model("heavy");
    }
    
    auto end = std::chrono::high_resolution_clock::now();
    auto duration_us = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
    
    // Average time per switch should be sub-10us
    double avg_switch_us = static_cast<double>(duration_us) / 100000.0;
    
    EXPECT_EQ(manager_->get_active_model_id(), "heavy");
    EXPECT_LT(avg_switch_us, 10.0);
}

TEST_F(InferenceManagerTest, RoutesInferenceToActiveModel) {
    ON_CALL(*mock_engine_, load_model(_, _))
        .WillByDefault([](const std::string& id, const std::string&) -> Result<std::unique_ptr<IModelHandle>> {
            std::unique_ptr<IModelHandle> ptr = std::make_unique<MockModelHandle>(id);
            return Result<std::unique_ptr<IModelHandle>>(std::move(ptr));
        });
    manager_->initialize(contract_);

    manager_->switch_model("light");

    EXPECT_CALL(*mock_engine_, submit(_))
        .WillOnce([](InferenceRequest req) -> Result<uint64_t> {
            EXPECT_EQ(req.model_id, "light");
            return 42ULL;
        });

    InferenceResult mock_res;
    mock_res.request_id = 42ULL;
    mock_res.status = InferenceStatus::Completed;
    EXPECT_CALL(*mock_engine_, wait(42ULL, _))
        .WillOnce(Return(mock_res));

    std::vector<Tensor> inputs;
    std::vector<Tensor> outputs;
    auto res = manager_->infer(inputs, outputs);
    EXPECT_TRUE(bool(res));
}

// ---------------------------------------------------------------------------
// LlamaEngine Async & Streaming Backend Tests
// ---------------------------------------------------------------------------

TEST(LlamaEngineTest, CapabilityDiscovery) {
    LlamaEngine engine;
    auto caps = engine.get_capabilities();
    EXPECT_TRUE(caps.supports_async);
    EXPECT_TRUE(caps.supports_streaming);
    EXPECT_TRUE(caps.supports_batching);
    EXPECT_TRUE(caps.supports_quantization);
    EXPECT_FALSE(caps.supported_devices.empty());
}

TEST(LlamaEngineTest, AsyncSubmitWaitAndStreaming) {
    LlamaEngine engine;
    auto model_res = engine.load_model("llama-3-8b", "weights/llama-3-8b.gguf");
    ASSERT_TRUE(bool(model_res));
    auto model_handle = std::move(model_res.value());

    std::vector<std::string> streamed_tokens;
    std::mutex token_mutex;

    InferenceRequest req;
    req.model_handle = model_handle.get();
    req.model_id = model_handle->get_id();
    req.priority = 1;
    req.stream_callback = [&](const InferenceResultPartial& partial) {
        std::lock_guard<std::mutex> lock(token_mutex);
        streamed_tokens.push_back(partial.text_chunk);
    };

    auto sub_res = engine.submit(std::move(req));
    ASSERT_TRUE(bool(sub_res));
    uint64_t req_id = sub_res.value();

    auto wait_res = engine.wait(req_id);
    ASSERT_TRUE(bool(wait_res));

    auto result = wait_res.value();
    EXPECT_EQ(result.status, InferenceStatus::Completed);
    EXPECT_FALSE(result.outputs.empty());
    EXPECT_GT(result.latency_ms, 0.0);

    std::lock_guard<std::mutex> lock(token_mutex);
    EXPECT_FALSE(streamed_tokens.empty());
}

TEST(LlamaEngineTest, CancellationHandling) {
    LlamaEngine engine;
    auto model_res = engine.load_model("llama-3-8b", "weights/llama-3-8b.gguf");
    ASSERT_TRUE(bool(model_res));
    auto model_handle = std::move(model_res.value());

    InferenceRequest req;
    req.model_handle = model_handle.get();
    req.model_id = model_handle->get_id();

    auto sub_res = engine.submit(std::move(req));
    ASSERT_TRUE(bool(sub_res));
    uint64_t req_id = sub_res.value();

    auto cancel_res = engine.cancel(req_id);
    EXPECT_TRUE(bool(cancel_res));

    auto wait_res = engine.wait(req_id);
    ASSERT_TRUE(bool(wait_res));
    EXPECT_EQ(wait_res.value().status, InferenceStatus::Cancelled);
}

TEST(LlamaEngineTest, ConcurrentRequests) {
    LlamaEngine engine;
    auto model_res = engine.load_model("llama-3-8b", "weights/llama-3-8b.gguf");
    ASSERT_TRUE(bool(model_res));
    auto model_handle = std::move(model_res.value());

    constexpr int NUM_THREADS = 5;
    std::vector<std::thread> threads;
    std::atomic<int> success_count{0};

    for (int i = 0; i < NUM_THREADS; ++i) {
        threads.emplace_back([&, i]() {
            InferenceRequest req;
            req.model_handle = model_handle.get();
            req.model_id = model_handle->get_id();
            req.priority = i;

            auto sub_res = engine.submit(std::move(req));
            if (!sub_res) return;

            auto wait_res = engine.wait(sub_res.value());
            if (wait_res && wait_res.value().status == InferenceStatus::Completed) {
                success_count++;
            }
        });
    }

    for (auto& t : threads) {
        if (t.joinable()) t.join();
    }

    EXPECT_EQ(success_count.load(), NUM_THREADS);
}
