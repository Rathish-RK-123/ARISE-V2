#include "arise/backend/inference_manager.hpp"
#include "arise/backend/backend_interface.hpp"
#include "arise/contract.hpp"
#include "arise/phase1.hpp"

#include <gtest/gtest.h>
#include <gmock/gmock.h>
#include <memory>
#include <chrono>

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
    MOCK_METHOD(Result<void>, infer, (IModelHandle*, std::span<const Tensor>, std::span<Tensor>), (override));
};

} // namespace

class InferenceManagerTest : public ::testing::Test {
protected:
    void SetUp() override {
        logger_ = std::make_shared<Logger>(LogLevel::trace);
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

    EXPECT_CALL(*mock_engine_, infer(::testing::Property(&IModelHandle::get_id, "light"), _, _))
        .WillOnce(Return(Result<void>()));

    std::vector<Tensor> inputs;
    std::vector<Tensor> outputs;
    auto res = manager_->infer(inputs, outputs);
    EXPECT_TRUE(bool(res));
}
