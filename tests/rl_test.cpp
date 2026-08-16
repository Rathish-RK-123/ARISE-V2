#include <gtest/gtest.h>

#include "arise/backend/onnx_engine.hpp"
#include "arise/wal/plugin_abi.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace arise::backend;

namespace {

constexpr std::array<int64_t, 2> kStateShape{1, 48};
constexpr std::array<int64_t, 2> kActionShape{1, 12};
using State = std::array<float, 48>;

std::filesystem::path locate_file(const std::filesystem::path& relative_path) {
    for (const auto& candidate : {relative_path, std::filesystem::path("..") / relative_path,
                                  std::filesystem::path("../..") / relative_path}) {
        if (std::filesystem::is_regular_file(candidate)) return candidate;
    }
    return {};
}

std::filesystem::path policy_model_path() { return locate_file("models/rl/go1-velocity-ppo.onnx"); }
std::filesystem::path state_fixture_path() { return locate_file("tests/fixtures/rl_go1_velocity_states.csv"); }

std::filesystem::path plugin_library_path() {
#ifdef ARISE_RL_PLUGIN_PATH
    const std::filesystem::path configured_plugin(ARISE_RL_PLUGIN_PATH);
    if (std::filesystem::is_regular_file(configured_plugin)) return configured_plugin;
#endif
    return {};
}

std::vector<State> read_states() {
    std::ifstream stream(state_fixture_path());
    std::vector<State> states;
    std::string line;
    while (std::getline(stream, line)) {
        const auto first = line.find_first_not_of(" \t\r\n");
        if (first == std::string::npos || line[first] == '#') continue;
        std::stringstream row(line);
        std::string item;
        State state{};
        size_t column = 0;
        while (std::getline(row, item, ',')) {
            if (column == state.size()) return {};
            state[column++] = std::stof(item);
        }
        if (column != state.size()) return {};
        states.push_back(state);
    }
    return states;
}

Tensor as_state_input(State& values) {
    Tensor state;
    state.name = "obs";
    state.shape.assign(kStateShape.begin(), kStateShape.end());
    state.data_type = DataType::Float32;
    state.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(values.data()), values.size() * sizeof(float));
    return state;
}

InferenceResult submit_and_wait(ONNXEngine& engine, IModelHandle* handle, State& state) {
    InferenceRequest request;
    request.model_handle = handle;
    request.model_id = handle->get_id();
    request.inputs = {as_state_input(state)};
    const auto submitted = engine.submit(std::move(request));
    EXPECT_TRUE(submitted);
    if (!submitted) return {};
    const auto result = engine.wait(submitted.value(), std::chrono::seconds(15));
    EXPECT_TRUE(result);
    return result ? result.value() : InferenceResult{};
}

std::vector<float> copy_actions(const InferenceResult& result) {
    if (result.status != InferenceStatus::Completed || result.outputs.size() != 1) return {};
    const auto& action = result.outputs.front();
    if (action.name != "actions" || action.data_type != DataType::Float32 ||
        action.shape != std::vector<int64_t>(kActionShape.begin(), kActionShape.end()) ||
        action.data.size_bytes() != kActionShape[1] * sizeof(float)) return {};
    const auto* values = reinterpret_cast<const float*>(action.data.data());
    return {values, values + kActionShape[1]};
}

double l2_difference(const std::vector<float>& first, const std::vector<float>& second) {
    if (first.size() != second.size()) return 0.0;
    double squared_sum = 0.0;
    for (size_t index = 0; index < first.size(); ++index) {
        const double delta = static_cast<double>(first[index]) - static_cast<double>(second[index]);
        squared_sum += delta * delta;
    }
    return std::sqrt(squared_sum);
}

size_t process_rss_kib() {
    std::ifstream statm("/proc/self/statm");
    size_t ignored = 0;
    size_t resident_pages = 0;
    if (!(statm >> ignored >> resident_pages)) return 0;
    return resident_pages * 4U;
}

CTensor c_abi_state(State& state) {
    CTensor input{};
    input.name = "obs";
    input.shape = kStateShape.data();
    input.num_dims = kStateShape.size();
    input.data_type = 0;
    input.data = state.data();
    input.data_size = state.size() * sizeof(float);
    return input;
}

int invoke_c_abi(decltype(&arise_plugin_backend_infer) infer, decltype(&arise_plugin_free_output) free_output,
                 ARISEBackendHandle* backend, ARISEModelHandle* model, State& state, std::vector<float>* actions = nullptr) {
    auto input = c_abi_state(state);
    CTensor output{};
    const int result = infer(backend, model, &input, 1, &output, 1);
    if (result == 0 && actions != nullptr) {
        const auto* values = static_cast<const float*>(output.data);
        actions->assign(values, values + output.data_size / sizeof(float));
    }
    free_output(output.data);
    return result;
}

} // namespace

TEST(RLPolicyEngineTest, RunsRealGo1PpoPolicyOnSourceDerivedStates) {
    const auto model_path = policy_model_path();
    auto states = read_states();
    ASSERT_FALSE(model_path.empty());
    ASSERT_EQ(states.size(), 2U);
    ONNXEngine engine;
    const auto capabilities = engine.get_capabilities();
    EXPECT_TRUE(capabilities.supports_async);
    EXPECT_TRUE(capabilities.supports_batching);
    auto loaded = engine.load_model("go1-velocity-ppo", model_path.string());
    ASSERT_TRUE(loaded);
    auto handle = std::move(loaded).value();

    const auto forward = copy_actions(submit_and_wait(engine, handle.get(), states[0]));
    const auto reverse = copy_actions(submit_and_wait(engine, handle.get(), states[1]));
    ASSERT_EQ(forward.size(), kActionShape[1]);
    ASSERT_EQ(reverse.size(), kActionShape[1]);
    EXPECT_TRUE(std::all_of(forward.begin(), forward.end(), [](float value) { return std::isfinite(value); }));
    EXPECT_GT(*std::max_element(forward.begin(), forward.end()) - *std::min_element(forward.begin(), forward.end()), 1.0F);
    EXPECT_NEAR(forward[0], 0.2982564F, 1.0e-5F);
    EXPECT_NEAR(forward[11], -1.7286063F, 1.0e-5F);
    EXPECT_GT(l2_difference(forward, reverse), 0.5);
    const auto repeated = copy_actions(submit_and_wait(engine, handle.get(), states[0]));
    EXPECT_LT(l2_difference(forward, repeated), 1.0e-6);
    std::cout << std::fixed << std::setprecision(6) << "Go1 PPO real action: first=" << forward[0]
              << ", last=" << forward[11] << ", forward/reverse L2=" << l2_difference(forward, reverse) << '\n';
}

TEST(RLPolicyEngineTest, AsyncControlTicksRemainBelow200msAndRepeatedInferenceIsRssStable) {
    const auto model_path = policy_model_path();
    auto states = read_states();
    ASSERT_FALSE(model_path.empty());
    ASSERT_EQ(states.size(), 2U);
    const size_t rss_before = process_rss_kib();
    ONNXEngine engine;
    auto loaded = engine.load_model("go1-velocity-ppo", model_path.string());
    ASSERT_TRUE(loaded);
    auto handle = std::move(loaded).value();
    InferenceRequest request;
    request.model_handle = handle.get();
    request.model_id = handle->get_id();
    request.inputs = {as_state_input(states[0])};
    const auto submitted = engine.submit(std::move(request));
    ASSERT_TRUE(submitted);
    double maximum_tick_ms = 0.0;
    InferenceStatus status = InferenceStatus::Pending;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto tick_start = std::chrono::steady_clock::now();
        const auto polled = engine.poll(submitted.value());
        ASSERT_TRUE(polled);
        maximum_tick_ms = std::max(maximum_tick_ms, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tick_start).count());
        status = polled.value();
        if (status == InferenceStatus::Completed || status == InferenceStatus::Failed || status == InferenceStatus::Cancelled) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(status, InferenceStatus::Completed);
    const auto warm_result = engine.wait(submitted.value(), std::chrono::seconds(1));
    ASSERT_TRUE(warm_result);
    ASSERT_EQ(copy_actions(warm_result.value()).size(), kActionShape[1]);
    const size_t rss_after_warmup = process_rss_kib();
    for (size_t iteration = 0; iteration < 30; ++iteration) {
        EXPECT_EQ(copy_actions(submit_and_wait(engine, handle.get(), states[iteration % states.size()])).size(), kActionShape[1]);
    }
    const size_t rss_after_repeated = process_rss_kib();
    const size_t growth = rss_after_repeated > rss_after_warmup ? rss_after_repeated - rss_after_warmup : 0;
    std::cout << "Go1 PPO async/RSS: before=" << rss_before << " KiB, warm=" << rss_after_warmup
              << " KiB, after 30 real actions=" << rss_after_repeated << " KiB, repeated growth=" << growth
              << " KiB, max control tick=" << maximum_tick_ms << " ms\n";
    EXPECT_LT(maximum_tick_ms, 200.0);
    EXPECT_LT(growth, 4096U);
}

TEST(RLPolicyEngineTest, CancelsQueuedRealPolicyInferenceBeforeExecution) {
    const auto model_path = policy_model_path();
    auto states = read_states();
    ASSERT_FALSE(model_path.empty());
    ONNXEngine engine;
    auto loaded = engine.load_model("go1-velocity-ppo", model_path.string());
    ASSERT_TRUE(loaded);
    auto handle = std::move(loaded).value();
    const auto make_request = [&] {
        InferenceRequest request;
        request.model_handle = handle.get();
        request.model_id = handle->get_id();
        request.inputs = {as_state_input(states[0])};
        return request;
    };
    const auto first = engine.submit(make_request());
    const auto second = engine.submit(make_request());
    ASSERT_TRUE(first); ASSERT_TRUE(second);
    ASSERT_TRUE(engine.cancel(second.value()));
    const auto cancelled = engine.wait(second.value(), std::chrono::seconds(1));
    ASSERT_TRUE(cancelled);
    EXPECT_EQ(cancelled.value().status, InferenceStatus::Cancelled);
    const auto completed = engine.wait(first.value(), std::chrono::seconds(15));
    ASSERT_TRUE(completed);
    EXPECT_EQ(completed.value().status, InferenceStatus::Completed);
}

TEST(RLPolicyPluginTest, DynamicCAbiRoutesHandlesAndReturnsOwnedRealActions) {
    const auto model_path = policy_model_path();
    const auto plugin_path = plugin_library_path();
    auto states = read_states();
    ASSERT_FALSE(model_path.empty()); ASSERT_FALSE(plugin_path.empty()); ASSERT_EQ(states.size(), 2U);
    void* library = dlopen(plugin_path.c_str(), RTLD_NOW | RTLD_LOCAL);
    ASSERT_NE(library, nullptr) << dlerror();
    const auto create = reinterpret_cast<decltype(&arise_plugin_create)>(dlsym(library, "arise_plugin_create"));
    const auto destroy = reinterpret_cast<decltype(&arise_plugin_destroy)>(dlsym(library, "arise_plugin_destroy"));
    const auto create_backend = reinterpret_cast<decltype(&arise_plugin_create_backend)>(dlsym(library, "arise_plugin_create_backend"));
    const auto destroy_backend = reinterpret_cast<decltype(&arise_plugin_destroy_backend)>(dlsym(library, "arise_plugin_destroy_backend"));
    const auto load_model = reinterpret_cast<decltype(&arise_plugin_backend_load_model)>(dlsym(library, "arise_plugin_backend_load_model"));
    const auto unload_model = reinterpret_cast<decltype(&arise_plugin_backend_unload_model)>(dlsym(library, "arise_plugin_backend_unload_model"));
    const auto infer = reinterpret_cast<decltype(&arise_plugin_backend_infer)>(dlsym(library, "arise_plugin_backend_infer"));
    const auto free_output = reinterpret_cast<decltype(&arise_plugin_free_output)>(dlsym(library, "arise_plugin_free_output"));
    ASSERT_NE(create, nullptr); ASSERT_NE(destroy, nullptr); ASSERT_NE(create_backend, nullptr); ASSERT_NE(destroy_backend, nullptr);
    ASSERT_NE(load_model, nullptr); ASSERT_NE(unload_model, nullptr); ASSERT_NE(infer, nullptr); ASSERT_NE(free_output, nullptr);
    ARISEPluginHandle* plugin = create();
    ASSERT_NE(plugin, nullptr);
    ARISEBackendHandle* backend = create_backend(plugin, "ONNX");
    ASSERT_NE(backend, nullptr);
    EXPECT_EQ(load_model(backend, "../invalid", model_path.c_str()), nullptr);
    ARISEModelHandle* primary = load_model(backend, "go1-velocity-ppo-primary", model_path.c_str());
    ARISEModelHandle* secondary = load_model(backend, "go1-velocity-ppo-secondary", model_path.c_str());
    ASSERT_NE(primary, nullptr); ASSERT_NE(secondary, nullptr);
    auto input = c_abi_state(states[0]);
    CTensor output{};
    ASSERT_EQ(infer(backend, primary, &input, 1, &output, 1), 0);
    ASSERT_NE(output.data, nullptr); EXPECT_STREQ(output.name, "actions"); ASSERT_NE(output.shape, nullptr);
    EXPECT_EQ(output.num_dims, kActionShape.size()); EXPECT_TRUE(std::equal(kActionShape.begin(), kActionShape.end(), output.shape));
    EXPECT_EQ(output.data_type, 0); EXPECT_EQ(output.data_size, kActionShape[1] * sizeof(float));
    const auto* primary_values = static_cast<const float*>(output.data);
    std::vector<float> primary_actions(primary_values, primary_values + kActionShape[1]);
    EXPECT_TRUE(std::all_of(primary_actions.begin(), primary_actions.end(), [](float value) { return std::isfinite(value); }));
    free_output(output.data);
    std::vector<float> secondary_actions;
    ASSERT_EQ(invoke_c_abi(infer, free_output, backend, secondary, states[0], &secondary_actions), 0);
    EXPECT_LT(l2_difference(primary_actions, secondary_actions), 1.0e-6);
    auto malformed = input;
    const std::array<int64_t, 2> malformed_shape{1, 47};
    malformed.shape = malformed_shape.data();
    CTensor invalid_output{};
    EXPECT_EQ(infer(backend, primary, &malformed, 1, &invalid_output, 1), -1);
    unload_model(backend, secondary); unload_model(backend, primary); destroy_backend(backend); destroy(plugin);
    EXPECT_EQ(dlclose(library), 0);
}

TEST(RLPolicyPluginTest, FrequencyDegradationReducesRealPolicyExecutionAndRecoveryRestoresAdmission) {
    const auto model_path = policy_model_path();
    auto states = read_states();
    ASSERT_FALSE(model_path.empty()); ASSERT_EQ(states.size(), 2U);
    ARISEPluginHandle* plugin = arise_plugin_create(); ASSERT_NE(plugin, nullptr);
    ARISEBackendHandle* backend = arise_plugin_create_backend(plugin, "ONNX"); ASSERT_NE(backend, nullptr);
    ARISEModelHandle* model = arise_plugin_backend_load_model(backend, "go1-velocity-ppo", model_path.c_str()); ASSERT_NE(model, nullptr);
    const auto count_executed = [&] {
        size_t executed = 0;
        for (size_t request = 0; request < 6; ++request) {
            const int result = invoke_c_abi(arise_plugin_backend_infer, arise_plugin_free_output, backend, model, states[0]);
            if (result == 0) ++executed; else EXPECT_EQ(result, -2);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return executed;
    };
    const size_t nominal = count_executed(); EXPECT_EQ(nominal, 6U);
    CActionPayload action{}; action.type = ARISE_ACTION_RATE_CHANGE; action.data.rate_change.target_rate = 2.0F;
    arise_plugin_execute_action(plugin, "REDUCE_POLICY_FREQUENCY", &action);
    const size_t degraded = count_executed(); EXPECT_EQ(degraded, 1U);
    arise_plugin_execute_action(plugin, "RESTORE_NOMINAL", nullptr);
    EXPECT_EQ(invoke_c_abi(arise_plugin_backend_infer, arise_plugin_free_output, backend, model, states[0]), 0);
    std::cout << "Go1 PPO degradation cost: nominal=" << nominal << " real actions/6 requests; 2 Hz degraded=" << degraded
              << "/6; recovery admitted immediate next request\n";
    CStateGraph* graph = arise_plugin_get_graph(plugin);
    ASSERT_NE(graph, nullptr); ASSERT_EQ(graph->num_nodes, 4U); EXPECT_STREQ(graph->nodes[1].name, "REDUCE_POLICY_FREQUENCY");
    arise_plugin_free_graph(graph);
    arise_plugin_backend_unload_model(backend, model); arise_plugin_destroy_backend(backend); arise_plugin_destroy(plugin);
}

TEST(RLPolicyPluginTest, MetricsDescribeActualPolicyOperations) {
    ARISEPluginHandle* plugin = arise_plugin_create(); ASSERT_NE(plugin, nullptr);
    CMetricDef* metrics = nullptr;
    ASSERT_EQ(arise_plugin_get_metrics(plugin, &metrics), 4U); ASSERT_NE(metrics, nullptr);
    EXPECT_STREQ(metrics[0].name, "policy_latency_ms"); EXPECT_STREQ(metrics[1].name, "policy_inferences_per_sec");
    EXPECT_STREQ(metrics[2].name, "policy_state_dimension"); EXPECT_STREQ(metrics[3].name, "policy_action_dimension");
    arise_plugin_free_metrics(metrics); arise_plugin_destroy(plugin);
}
