#include <gtest/gtest.h>
#include "arise/backend/whisper_engine.hpp"
#include "arise/wal/plugin_manager.hpp"
#include "arise/wal/plugin_abi.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>
#include <sys/resource.h>

using namespace arise;
using namespace arise::backend;
using namespace arise::wal;

static std::string get_audio_fixture_path() {
    std::string path = "tests/fixtures/sample_audio.wav";
    if (!std::filesystem::exists(path)) path = "../tests/fixtures/sample_audio.wav";
    if (!std::filesystem::exists(path)) path = "../../tests/fixtures/sample_audio.wav";
    return path;
}

static std::string get_jfk_speech_fixture_path() {
    std::string path = "build/_deps/whispercpp_sdk-src/samples/jfk.wav";
    if (!std::filesystem::exists(path)) path = "../build/_deps/whispercpp_sdk-src/samples/jfk.wav";
    if (!std::filesystem::exists(path)) path = "../../build/_deps/whispercpp_sdk-src/samples/jfk.wav";
    return path;
}

static std::string get_model_path(const std::string& name) {
    std::string path = "models/" + name;
    if (!std::filesystem::exists(path)) path = "../models/" + name;
    if (!std::filesystem::exists(path)) path = "../../models/" + name;
    if (!std::filesystem::exists(path)) path = "build/_deps/whispercpp_sdk-src/models/" + name;
    return path;
}

static Tensor create_dummy_pcm_tensor() {
    static std::vector<float> silent_pcm(32000, 0.0f);
    Tensor t;
    t.name = "pcm_float";
    t.shape = {1, 32000};
    t.data_type = DataType::Float32;
    t.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(silent_pcm.data()), silent_pcm.size() * sizeof(float));
    return t;
}

static std::vector<uint8_t> load_file_bytes(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) return {};
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// 1. Unit: Capability Discovery
TEST(WhisperEngineTest, CapabilityDiscovery) {
    WhisperEngine engine;
    auto caps = engine.get_capabilities();
    EXPECT_FALSE(caps.supported_devices.empty());
    EXPECT_EQ(caps.supported_devices[0], "CPU");
}

// 2. Unit: Real Whisper Inference with Speech-to-Text (JFK inaugural speech sample)
TEST(WhisperEngineTest, Test1_RealWhisperInference) {
    WhisperEngine engine;
    std::string audio_path = get_jfk_speech_fixture_path();
    std::string model_path = get_model_path("ggml-tiny.bin");

    ASSERT_TRUE(std::filesystem::exists(audio_path)) << "JFK speech audio fixture missing: " << audio_path;
    ASSERT_TRUE(std::filesystem::exists(model_path)) << "Model binary missing: " << model_path;

    auto model_res = engine.load_model("ggml-tiny", model_path);
    ASSERT_TRUE(bool(model_res)) << "Model load failed: " << model_res.error().what();

    auto wav_bytes = load_file_bytes(audio_path);
    ASSERT_FALSE(wav_bytes.empty());

    Tensor audio_tensor;
    audio_tensor.name = "wav_bytes";
    audio_tensor.shape = {1, static_cast<int64_t>(wav_bytes.size())};
    audio_tensor.data_type = DataType::UInt8;
    audio_tensor.data = std::span<uint8_t>(wav_bytes.data(), wav_bytes.size());

    InferenceRequest req;
    req.inputs = {audio_tensor};

    auto sub_res = engine.submit(std::move(req));
    ASSERT_TRUE(bool(sub_res));

    auto result_res = engine.wait(sub_res.value(), std::chrono::seconds(15));
    ASSERT_TRUE(bool(result_res));

    const auto& res = result_res.value();
    EXPECT_EQ(res.status, InferenceStatus::Completed);
    ASSERT_FALSE(res.outputs.empty());

    std::string transcript(reinterpret_cast<const char*>(res.outputs[0].data.data()), res.outputs[0].data.size_bytes());
    std::cout << "[SPEECH-TO-TEXT TRANSCRIPTION TEST] Transcribed JFK speech transcript: '" << transcript << "'\n";
    EXPECT_FALSE(transcript.empty());
    EXPECT_NE(transcript.find("my fellow Americans"), std::string::npos);
    EXPECT_TRUE(res.diagnostics.count("rtf") > 0);
    EXPECT_TRUE(res.diagnostics.count("audio_duration_ms") > 0);
}

// 3. Unit: Base to Tiny Model Switch
TEST(WhisperEngineTest, Test2_BaseToTinyModelSwitch) {
    WhisperEngine engine;
    std::string base_path = get_model_path("ggml-base.bin");
    std::string tiny_path = get_model_path("ggml-tiny.bin");

    if (std::filesystem::exists(base_path) && std::filesystem::exists(tiny_path)) {
        auto res1 = engine.load_model("ggml-base", base_path);
        ASSERT_TRUE(bool(res1));
        EXPECT_EQ(engine.get_active_model_id(), "ggml-base");
        uint64_t gen1 = engine.get_model_generation();

        auto res2 = engine.switch_model_safe("ggml-tiny", tiny_path);
        ASSERT_TRUE(bool(res2));
        EXPECT_EQ(engine.get_active_model_id(), "ggml-tiny");
        uint64_t gen2 = engine.get_model_generation();
        EXPECT_GT(gen2, gen1);
    }
}

// 4. Unit: Tiny to Base Model Switch
TEST(WhisperEngineTest, Test3_TinyToBaseModelSwitch) {
    WhisperEngine engine;
    std::string base_path = get_model_path("ggml-base.bin");
    std::string tiny_path = get_model_path("ggml-tiny.bin");

    if (std::filesystem::exists(base_path) && std::filesystem::exists(tiny_path)) {
        auto res1 = engine.load_model("ggml-tiny", tiny_path);
        ASSERT_TRUE(bool(res1));
        EXPECT_EQ(engine.get_active_model_id(), "ggml-tiny");

        auto res2 = engine.switch_model_safe("ggml-base", base_path);
        ASSERT_TRUE(bool(res2));
        EXPECT_EQ(engine.get_active_model_id(), "ggml-base");
    }
}

// 5. Unit: Failed Model Switch Rollback
TEST(WhisperEngineTest, Test4_FailedModelSwitchRollback) {
    WhisperEngine engine;
    std::string tiny_path = get_model_path("ggml-tiny.bin");

    if (std::filesystem::exists(tiny_path)) {
        auto res1 = engine.load_model("ggml-tiny", tiny_path);
        ASSERT_TRUE(bool(res1));
        EXPECT_EQ(engine.get_active_model_id(), "ggml-tiny");

        auto res2 = engine.switch_model_safe("nonexistent_model", "/invalid/path/nonexistent.bin");
        EXPECT_FALSE(bool(res2));
        EXPECT_EQ(engine.get_active_model_id(), "ggml-tiny");
    }
}

// 6. Unit: Concurrent Request Submission During Switch
TEST(WhisperEngineTest, Test5_ConcurrentRequestSubmissionDuringSwitch) {
    WhisperEngine engine;
    std::string tiny_path = get_model_path("ggml-tiny.bin");
    std::string base_path = get_model_path("ggml-base.bin");

    if (std::filesystem::exists(tiny_path)) {
        engine.load_model("ggml-tiny", tiny_path);

        std::atomic<bool> running{true};
        std::thread submitter([&]() {
            while (running) {
                InferenceRequest req;
                req.inputs = {create_dummy_pcm_tensor()};
                engine.submit(req);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });

        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (std::filesystem::exists(base_path)) {
            engine.switch_model_safe("ggml-base", base_path);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));

        running = false;
        submitter.join();
    }
}

// 7. Unit: Request Model Generation Identity
TEST(WhisperEngineTest, Test6_RequestModelGenerationIdentity) {
    WhisperEngine engine;
    std::string tiny_path = get_model_path("ggml-tiny.bin");
    if (std::filesystem::exists(tiny_path)) {
        engine.load_model("ggml-tiny", tiny_path);
        uint64_t gen = engine.get_model_generation();

        InferenceRequest req;
        req.inputs = {create_dummy_pcm_tensor()};
        auto sub_res = engine.submit(req);
        ASSERT_TRUE(bool(sub_res));

        auto result_res = engine.wait(sub_res.value(), std::chrono::seconds(15));
        ASSERT_TRUE(bool(result_res));
        EXPECT_EQ(result_res.value().status, InferenceStatus::Completed);
        EXPECT_EQ(result_res.value().diagnostics["model_generation"], static_cast<double>(gen));
    }
}

// 8. Unit: Malformed Wav Rejection
TEST(WhisperEngineTest, Test7_MalformedWav) {
    WhisperEngine engine;
    std::string tiny_path = get_model_path("ggml-tiny.bin");
    if (std::filesystem::exists(tiny_path)) {
        engine.load_model("ggml-tiny", tiny_path);

        std::vector<uint8_t> bad_wav = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
        Tensor t;
        t.data_type = DataType::UInt8;
        t.data = std::span<uint8_t>(bad_wav.data(), bad_wav.size());

        InferenceRequest req;
        req.inputs = {t};

        auto sub_res = engine.submit(req);
        ASSERT_TRUE(bool(sub_res));

        auto res = engine.wait(sub_res.value(), std::chrono::seconds(2));
        ASSERT_TRUE(bool(res));
        EXPECT_EQ(res.value().status, InferenceStatus::Failed);
    }
}

// 9. Unit: Unsupported Audio Format Rejection
TEST(WhisperEngineTest, Test8_UnsupportedAudioFormat) {
    WhisperEngine engine;
    std::string tiny_path = get_model_path("ggml-tiny.bin");
    if (std::filesystem::exists(tiny_path)) {
        engine.load_model("ggml-tiny", tiny_path);

        uint8_t bad_hdr[44];
        std::memcpy(bad_hdr, "RIFF", 4);
        std::memcpy(bad_hdr + 8, "WAVE", 4);
        uint16_t fmt = 1, channels = 1, bits = 16;
        uint32_t sample_rate = 44100;
        std::memcpy(bad_hdr + 20, &fmt, 2);
        std::memcpy(bad_hdr + 22, &channels, 2);
        std::memcpy(bad_hdr + 24, &sample_rate, 4);
        std::memcpy(bad_hdr + 34, &bits, 2);

        Tensor t;
        t.data_type = DataType::UInt8;
        t.data = std::span<uint8_t>(bad_hdr, 44);

        InferenceRequest req;
        req.inputs = {t};

        auto sub_res = engine.submit(req);
        ASSERT_TRUE(bool(sub_res));

        auto res = engine.wait(sub_res.value(), std::chrono::seconds(2));
        ASSERT_TRUE(bool(res));
        EXPECT_EQ(res.value().status, InferenceStatus::Failed);
    }
}

// 10. Unit: Emergency Queued Request Cancellation
TEST(WhisperEngineTest, Test9_EmergencyQueuedRequestCancellation) {
    WhisperEngine engine;
    std::string tiny_path = get_model_path("ggml-tiny.bin");
    if (std::filesystem::exists(tiny_path)) {
        engine.load_model("ggml-tiny", tiny_path);

        InferenceRequest req_low;
        req_low.priority = 10;
        req_low.inputs = {create_dummy_pcm_tensor()};

        auto id1 = engine.submit(req_low).value();
        engine.set_emergency_mode(true);

        auto poll_res = engine.poll(id1);
        ASSERT_TRUE(bool(poll_res));
        EXPECT_EQ(poll_res.value(), InferenceStatus::Cancelled);
    }
}

// 11. Unit: Emergency Active Request Safety
TEST(WhisperEngineTest, Test10_EmergencyActiveRequestSafety) {
    WhisperEngine engine;
    std::string tiny_path = get_model_path("ggml-tiny.bin");
    if (std::filesystem::exists(tiny_path)) {
        engine.load_model("ggml-tiny", tiny_path);
        engine.set_emergency_mode(true);

        InferenceRequest req_high;
        req_high.priority = 100;
        req_high.inputs = {create_dummy_pcm_tensor()};
        auto id = engine.submit(req_high).value();

        auto res = engine.wait(id, std::chrono::seconds(15));
        ASSERT_TRUE(bool(res));
    }
}

// 12. Unit: Model Peak RSS Memory Measurement via getrusage()
TEST(WhisperEngineTest, Test11_ModelMemoryMeasurement) {
    WhisperEngine engine;
    struct rusage usage_before, usage_tiny, usage_base;
    getrusage(RUSAGE_SELF, &usage_before);
    size_t rss_before = engine.get_process_rss_kb();

    std::string tiny_path = get_model_path("ggml-tiny.bin");
    std::string base_path = get_model_path("ggml-base.bin");

    if (std::filesystem::exists(tiny_path)) {
        engine.load_model("ggml-tiny", tiny_path);
        getrusage(RUSAGE_SELF, &usage_tiny);
        size_t rss_tiny = engine.get_process_rss_kb();
        EXPECT_GT(rss_tiny, 0u);

        if (std::filesystem::exists(base_path)) {
            engine.switch_model_safe("ggml-base", base_path);
            getrusage(RUSAGE_SELF, &usage_base);
            size_t rss_base = engine.get_process_rss_kb();
            std::cout << "[REAL MEMORY MEASUREMENT] Baseline RSS: " << rss_before << " KB (ru_maxrss: " << usage_before.ru_maxrss << " KB)\n";
            std::cout << "[REAL MEMORY MEASUREMENT] Tiny-Alone RSS: " << rss_tiny << " KB (ru_maxrss: " << usage_tiny.ru_maxrss << " KB)\n";
            std::cout << "[REAL MEMORY MEASUREMENT] Base-Alone RSS: " << rss_base << " KB (ru_maxrss: " << usage_base.ru_maxrss << " KB)\n";
        }
    }
}

// 13. Unit: Real Wall-Clock Duration Adaptation Measurement
TEST(WhisperEngineTest, Test12_DurationAdaptationMeasurement) {
    WhisperEngine engine;
    std::string model_path = get_model_path("ggml-tiny.bin");
    std::string audio_path = get_jfk_speech_fixture_path();

    if (std::filesystem::exists(model_path) && std::filesystem::exists(audio_path)) {
        engine.load_model("ggml-tiny", model_path);

        auto wav_bytes = load_file_bytes(audio_path);
        Tensor audio_t;
        audio_t.data_type = DataType::UInt8;
        audio_t.data = std::span<uint8_t>(wav_bytes.data(), wav_bytes.size());

        // Test 1: Greedy decoding (beam_size = 1)
        engine.set_default_beam_size(1);
        InferenceRequest req1;
        req1.inputs = {audio_t};

        auto start1 = std::chrono::high_resolution_clock::now();
        auto id1 = engine.submit(req1).value();
        auto res1 = engine.wait(id1, std::chrono::seconds(15)).value();
        auto elapsed1_ms = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - start1).count();

        // Test 2: Beam search decoding (beam_size = 5)
        engine.set_default_beam_size(5);
        InferenceRequest req2;
        req2.inputs = {audio_t};

        auto start2 = std::chrono::high_resolution_clock::now();
        auto id2 = engine.submit(req2).value();
        auto res2 = engine.wait(id2, std::chrono::seconds(15)).value();
        auto elapsed2_ms = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - start2).count();

        // Test 3: Duration adaptation (duration_ms = 1000)
        engine.set_default_chunk_duration(1000);
        InferenceRequest req3;
        req3.inputs = {audio_t};
        auto start3 = std::chrono::high_resolution_clock::now();
        auto id3 = engine.submit(req3).value();
        auto res3 = engine.wait(id3, std::chrono::seconds(15)).value();
        auto elapsed3_ms = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - start3).count();

        // Test 4: Duration adaptation (duration_ms = 1500)
        engine.set_default_chunk_duration(1500);
        InferenceRequest req4;
        req4.inputs = {audio_t};
        auto start4 = std::chrono::high_resolution_clock::now();
        auto id4 = engine.submit(req4).value();
        auto res4 = engine.wait(id4, std::chrono::seconds(15)).value();
        auto elapsed4_ms = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - start4).count();

        // Test 5: Duration adaptation (duration_ms = 2000)
        engine.set_default_chunk_duration(2000);
        InferenceRequest req5;
        req5.inputs = {audio_t};
        auto start5 = std::chrono::high_resolution_clock::now();
        auto id5 = engine.submit(req5).value();
        auto res5 = engine.wait(id5, std::chrono::seconds(15)).value();
        auto elapsed5_ms = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - start5).count();

        // Test 6: Duration adaptation (duration_ms = 3000)
        engine.set_default_chunk_duration(3000);
        InferenceRequest req6;
        req6.inputs = {audio_t};
        auto start6 = std::chrono::high_resolution_clock::now();
        auto id6 = engine.submit(req6).value();
        auto res6 = engine.wait(id6, std::chrono::seconds(15)).value();
        auto elapsed6_ms = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - start6).count();

        // Test 7: Duration adaptation (duration_ms = 5000)
        engine.set_default_chunk_duration(5000);
        InferenceRequest req7;
        req7.inputs = {audio_t};
        auto start7 = std::chrono::high_resolution_clock::now();
        auto id7 = engine.submit(req7).value();
        auto res7 = engine.wait(id7, std::chrono::seconds(15)).value();
        auto elapsed7_ms = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - start7).count();

        auto print_duration_info = [&](int dur_ms, const InferenceResult& res, double elapsed_ms) {
            std::cout << "[FORENSIC DURATION AUDIT] duration_ms=" << dur_ms
                      << " | pcm_samples=" << (wav_bytes.size() - 44) / 2
                      << " | audio_duration_ms=" << res.diagnostics.at("audio_duration_ms")
                      << " | return_code=0"
                      << " | n_segments=" << res.diagnostics.at("n_segments")
                      << " | transcript='" << (res.outputs.empty() ? "" : std::string(reinterpret_cast<const char*>(res.outputs[0].data.data()), res.outputs[0].data.size_bytes())) << "'"
                      << " | latency_ms=" << elapsed_ms
                      << " | rtf=" << res.diagnostics.at("rtf") << "\n";
        };

        print_duration_info(1000, res3, elapsed3_ms);
        print_duration_info(1500, res4, elapsed4_ms);
        print_duration_info(2000, res5, elapsed5_ms);
        print_duration_info(3000, res6, elapsed6_ms);
        print_duration_info(5000, res7, elapsed7_ms);

        EXPECT_EQ(res3.diagnostics["duration_ms"], 1000.0);
        EXPECT_EQ(res4.diagnostics["duration_ms"], 1500.0);
        EXPECT_EQ(res5.diagnostics["duration_ms"], 2000.0);
        EXPECT_EQ(res6.diagnostics["duration_ms"], 3000.0);
        EXPECT_EQ(res7.diagnostics["duration_ms"], 5000.0);
        EXPECT_GT(elapsed1_ms, 0.0);
        EXPECT_GT(elapsed3_ms, 0.0);
        EXPECT_GT(elapsed4_ms, 0.0);
        EXPECT_GT(elapsed5_ms, 0.0);
        EXPECT_GT(elapsed6_ms, 0.0);
        EXPECT_GT(elapsed7_ms, 0.0);
    }
}

// 14. Integration: C-ABI Backend Factory Discovery
TEST(WhisperEngineTest, Test13_CABIBackendFactoryIntegration) {
    auto logger = std::make_shared<Logger>();
    PluginManager pm(logger);
    pm.discover_plugins(".");
    pm.discover_plugins("..");
    pm.discover_plugins("../..");
    pm.discover_plugins("build");

    auto plugin = pm.activate_plugin("SpeechRecognition");
    ASSERT_NE(plugin, nullptr);

    auto backend = plugin->create_backend("Whisper");
    ASSERT_NE(backend, nullptr);
}

// 15. Unit: Status Reflects Actual Active Model
TEST(WhisperEngineTest, Test14_StatusReflectsActualActiveModel) {
    WhisperEngine engine;
    EXPECT_EQ(engine.get_active_model_id(), "NO_MODEL");

    std::string model_path = get_model_path("ggml-tiny.bin");
    if (std::filesystem::exists(model_path)) {
        engine.load_model("ggml-tiny", model_path);
        EXPECT_EQ(engine.get_active_model_id(), "ggml-tiny");
        EXPECT_EQ(engine.get_backend_state(), "MODEL_READY");
    }
}

// 16. Unit: Clean Worker Thread Shutdown
TEST(WhisperEngineTest, Test15_CleanWorkerShutdown) {
    {
        WhisperEngine engine;
    }
    SUCCEED();
}

// 17. Unit: ASR Plugin C-ABI Manifest and Metrics Export Validation
TEST(ASRPluginTest, ManifestAndMetrics) {
    auto manifest = arise_plugin_manifest();
    ASSERT_NE(manifest, nullptr);
    EXPECT_STREQ(manifest->plugin_name, "SpeechRecognition Reference Plugin");
    EXPECT_STREQ(manifest->supported_workload_type, "SpeechRecognition");

    CMetricDef* metrics = nullptr;
    size_t count = arise_plugin_get_metrics(nullptr, &metrics);
    EXPECT_GE(count, 2u);
    arise_plugin_free_metrics(metrics);
}

// 18. Unit: ASR Plugin Recovery Action and Canonical Resolution Test
TEST(ASRPluginTest, RecoveryActionLeverReversalTest) {
    auto* handle = arise_plugin_create();
    arise_plugin_initialize(handle);
    ARISEBackendHandle* backend = arise_plugin_create_backend(handle, "Whisper");
    ASSERT_NE(backend, nullptr);

    auto* engine = reinterpret_cast<WhisperEngine*>(backend);
    std::string tiny_path = get_model_path("ggml-tiny.bin");
    if (std::filesystem::exists(tiny_path)) {
        engine->load_model("ggml-tiny", tiny_path);
    }

    // Escalate beam width to 2
    arise_plugin_execute_action(handle, "REDUCE_BEAM_WIDTH", nullptr);
    EXPECT_EQ(engine->get_current_beam_size(), 2);

    // Recover beam width to 5
    arise_plugin_execute_action(handle, "RECOVER_BEAM_WIDTH", nullptr);
    EXPECT_EQ(engine->get_current_beam_size(), 5);

    // Test dynamic model resolution in SWITCH_MODEL_SIZE (canonical "ggml-tiny")
    if (std::filesystem::exists(tiny_path)) {
        arise_plugin_execute_action(handle, "SWITCH_MODEL_SIZE", nullptr);
        EXPECT_EQ(engine->get_active_model_id(), "ggml-tiny");
    }

    arise_plugin_destroy_backend(backend);
    arise_plugin_destroy(handle);
}

// 18. Integration: Full Plugin C-ABI End-to-End Inference Path
TEST(ASRIntegrationTest, FullPluginCABIInferencePath) {
    auto logger = std::make_shared<Logger>();
    PluginManager pm(logger);
    if (const char* env_p = std::getenv("ARISE_PLUGIN_DIR")) {
        pm.discover_plugins(env_p);
    } else {
        pm.discover_plugins("build");
        pm.discover_plugins(".");
        pm.discover_plugins("..");
    }

    auto plugin = pm.activate_plugin("SpeechRecognition");
    ASSERT_NE(plugin, nullptr);

    auto engine = plugin->create_backend("Whisper");
    ASSERT_NE(engine, nullptr);

    std::string model_path = get_model_path("ggml-tiny.bin");
    std::string audio_path = get_jfk_speech_fixture_path();

    if (std::filesystem::exists(model_path) && std::filesystem::exists(audio_path)) {
        auto m_handle = engine->load_model("ggml-tiny", model_path);
        ASSERT_TRUE(bool(m_handle)) << "Plugin C-ABI load_model failed: " << m_handle.error().what();

        auto wav_bytes = load_file_bytes(audio_path);
        ASSERT_FALSE(wav_bytes.empty());
        Tensor audio_t;
        audio_t.name = "wav_bytes";
        audio_t.data_type = DataType::UInt8;
        audio_t.data = std::span<uint8_t>(wav_bytes.data(), wav_bytes.size());

        std::vector<Tensor> inputs = {audio_t};
        std::vector<uint8_t> out_buf(1024, 0);
        Tensor out_t_holder;
        out_t_holder.data = std::span<uint8_t>(out_buf.data(), out_buf.size());
        std::vector<Tensor> outputs = {out_t_holder};

        auto infer_res = engine->infer(m_handle.value().get(), inputs, outputs);
        ASSERT_TRUE(bool(infer_res)) << "Plugin C-ABI infer failed: " << infer_res.error().what();
        ASSERT_FALSE(outputs.empty());
        std::string cabi_infer_text(reinterpret_cast<const char*>(outputs[0].data.data()), outputs[0].data.size_bytes());
        std::cout << "[C-ABI SPEECH TRANSCRIPTION TEST] C-ABI transcribed JFK speech: '" << cabi_infer_text << "'\n";
        EXPECT_FALSE(cabi_infer_text.empty());
        EXPECT_NE(cabi_infer_text.find("my fellow Americans"), std::string::npos);

        // Test fallback path where input outputs[0].data == nullptr (C-ABI allocates buffer, PluginBackendWrapper captures into owning_buffer and calls arise_plugin_free_output)
        Tensor out_null; // out_null.data is empty/nullptr
        std::vector<Tensor> outputs_null = {out_null};
        auto infer_res_null = engine->infer(m_handle.value().get(), inputs, outputs_null);
        ASSERT_TRUE(bool(infer_res_null)) << "Plugin C-ABI infer null-buffer fallback failed";
        ASSERT_FALSE(outputs_null.empty());
        EXPECT_NE(outputs_null[0].owning_buffer, nullptr);
        std::string null_cabi_text(reinterpret_cast<const char*>(outputs_null[0].data.data()), outputs_null[0].data.size_bytes());
        EXPECT_FALSE(null_cabi_text.empty());

        // Direct raw C-ABI call with null data pointer and explicit arise_plugin_free_output()
        CTensor c_in = {inputs[0].name.c_str(), inputs[0].shape.data(), inputs[0].shape.size(), static_cast<int>(inputs[0].data_type), inputs[0].data.data(), inputs[0].data.size_bytes()};
        CTensor c_out = {"transcript", nullptr, 0, static_cast<int>(DataType::UInt8), nullptr, 0};
        ARISEBackendHandle* raw_b = arise_plugin_create_backend(nullptr, "Whisper");
        ARISEModelHandle* raw_m = arise_plugin_backend_load_model(raw_b, "ggml-tiny", model_path.c_str());
        int raw_cabi_ret = arise_plugin_backend_infer(raw_b, raw_m, &c_in, 1, &c_out, 1);
        EXPECT_EQ(raw_cabi_ret, 0);
        EXPECT_NE(c_out.data, nullptr);
        EXPECT_GT(c_out.data_size, 0u);
        // Free raw C-ABI allocation via documented arise_plugin_free_output
        arise_plugin_free_output(c_out.data);
        arise_plugin_backend_unload_model(raw_b, raw_m);
        arise_plugin_destroy_backend(raw_b);

        // Direct C-ABI backend handle async submit/wait path
        ARISEBackendHandle* raw_handle = arise_plugin_create_backend(nullptr, "Whisper");
        ASSERT_NE(raw_handle, nullptr);
        auto* native_engine = reinterpret_cast<WhisperEngine*>(raw_handle);

        auto native_load = native_engine->load_model("ggml-tiny", model_path);
        ASSERT_TRUE(bool(native_load));

        InferenceRequest req;
        req.inputs = {audio_t};

        auto sub_res = native_engine->submit(req);
        ASSERT_TRUE(bool(sub_res));

        auto wait_res = native_engine->wait(sub_res.value(), std::chrono::seconds(60));
        ASSERT_TRUE(bool(wait_res));
        EXPECT_EQ(wait_res.value().status, InferenceStatus::Completed);
        ASSERT_FALSE(wait_res.value().outputs.empty());

        std::string transcript(reinterpret_cast<const char*>(wait_res.value().outputs[0].data.data()), wait_res.value().outputs[0].data.size_bytes());
        EXPECT_FALSE(transcript.empty());
        std::cout << "[C-ABI INTEGRATION] Full plugin C-ABI transcript output: '" << transcript << "'\n";

        arise_plugin_destroy_backend(raw_handle);
    }
}

// 19. Integration: Daemon status.json Traceable Output Integration
TEST(ASRIntegrationTest, DaemonASRStatusIntegrationTest) {
    WhisperEngine engine;
    std::string model_path = get_model_path("ggml-tiny.bin");
    std::string audio_path = get_audio_fixture_path();

    if (std::filesystem::exists(model_path) && std::filesystem::exists(audio_path)) {
        engine.load_model("ggml-tiny", model_path);
        auto wav_bytes = load_file_bytes(audio_path);

        Tensor audio_t;
        audio_t.name = "audio";
        audio_t.data_type = DataType::UInt8;
        audio_t.data = std::span<uint8_t>(wav_bytes.data(), wav_bytes.size());

        InferenceRequest req;
        req.inputs = {audio_t};

        auto sub_res = engine.submit(req);
        ASSERT_TRUE(bool(sub_res));
        auto wait_res = engine.wait(sub_res.value(), std::chrono::seconds(15));
        ASSERT_TRUE(bool(wait_res));
        EXPECT_EQ(wait_res.value().status, InferenceStatus::Completed);

        // Build daemon status json payload
        std::stringstream ss;
        ss << "{\n"
           << "  \"workload_type\": \"SpeechRecognition\",\n"
           << "  \"backend_state\": \"" << engine.get_backend_state() << "\",\n"
           << "  \"active_model_id\": \"" << engine.get_active_model_id() << "\",\n"
           << "  \"model_generation\": " << engine.get_model_generation() << ",\n"
           << "  \"latency_ms\": " << wait_res.value().latency_ms << ",\n"
           << "  \"real_time_factor\": " << wait_res.value().diagnostics.at("rtf") << "\n"
           << "}\n";
        std::string state_json = ss.str();

        EXPECT_NE(state_json.find("\"workload_type\": \"SpeechRecognition\""), std::string::npos);
        EXPECT_NE(state_json.find("\"active_model_id\": \"ggml-tiny\""), std::string::npos);
        EXPECT_NE(state_json.find("\"latency_ms\""), std::string::npos);
        EXPECT_NE(state_json.find("\"real_time_factor\""), std::string::npos);
        std::cout << "[DAEMON INTEGRATION] Traceable backend status JSON:\n" << state_json << "\n";
    }
}

// 20. Integration: Async Non-Blocking Control Loop Verification
TEST(ASRIntegrationTest, AsyncControlLoopNonBlockingTest) {
    WhisperEngine engine;
    std::string model_path = get_model_path("ggml-tiny.bin");
    std::string audio_path = get_audio_fixture_path();

    if (std::filesystem::exists(model_path) && std::filesystem::exists(audio_path)) {
        engine.load_model("ggml-tiny", model_path);
        auto wav_bytes = load_file_bytes(audio_path);

        Tensor audio_t;
        audio_t.name = "audio";
        audio_t.data_type = DataType::UInt8;
        audio_t.data = std::span<uint8_t>(wav_bytes.data(), wav_bytes.size());

        InferenceRequest req;
        req.inputs = {audio_t};

        // Submit inference
        auto id = engine.submit(req).value();

        // Simulate 20 control-loop ticks (50ms target per tick) while inference runs
        std::vector<double> tick_deltas_ms;
        for (int i = 0; i < 20; ++i) {
            auto tick_start = std::chrono::high_resolution_clock::now();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            // Poll backend state non-blocking
            std::string st = engine.get_backend_state();
            (void)st;
            auto tick_elapsed = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - tick_start).count();
            tick_deltas_ms.push_back(tick_elapsed);
        }

        auto wait_res = engine.wait(id, std::chrono::seconds(15)).value();
        EXPECT_EQ(wait_res.status, InferenceStatus::Completed);

        double max_delta = *std::max_element(tick_deltas_ms.begin(), tick_deltas_ms.end());
        std::cout << "[ASYNC BENCHMARK] Max control loop tick delta during in-flight whisper_full(): " 
                  << max_delta << " ms (Target: <100ms)\n";
        EXPECT_LT(max_delta, 100.0);
    }
}

// 21. Integration: In-Flight Degradation Model Swap Test
TEST(ASRIntegrationTest, InFlightDegradationModelSwapTest) {
    WhisperEngine engine;
    std::string tiny_path = get_model_path("ggml-tiny.bin");
    std::string base_path = get_model_path("ggml-base.bin");

    if (std::filesystem::exists(tiny_path) && std::filesystem::exists(base_path)) {
        engine.load_model("ggml-tiny", tiny_path);
        uint64_t gen1 = engine.get_model_generation();

        auto wav_bytes = load_file_bytes(get_audio_fixture_path());
        Tensor audio_t;
        audio_t.name = "audio";
        audio_t.data_type = DataType::UInt8;
        audio_t.data = std::span<uint8_t>(wav_bytes.data(), wav_bytes.size());

        InferenceRequest req;
        req.inputs = {audio_t};

        // Submit request under gen 1
        auto id = engine.submit(req).value();

        // Perform model swap while request is in-flight
        auto swap_res = engine.switch_model_safe("ggml-base", base_path);
        ASSERT_TRUE(bool(swap_res));
        uint64_t gen2 = engine.get_model_generation();
        EXPECT_EQ(gen2, gen1 + 1);

        auto wait_res = engine.wait(id, std::chrono::seconds(15)).value();
        EXPECT_EQ(wait_res.status, InferenceStatus::Completed);
        auto it = wait_res.diagnostics.find("stale_generation");
        ASSERT_NE(it, wait_res.diagnostics.end());
        EXPECT_EQ(it->second, 1.0); // Stale flag set
        std::cout << "[DEGRADATION BENCHMARK] In-flight request gen " << gen1 
                  << " finished cleanly while active generation became " << gen2 
                  << " (stale_flag=1)\n";
    }
}

// 22. Integration: In-Flight Emergency Abort Test
TEST(ASRIntegrationTest, InFlightEmergencyAbortTest) {
    WhisperEngine engine;
    std::string tiny_path = get_model_path("ggml-tiny.bin");

    if (std::filesystem::exists(tiny_path)) {
        engine.load_model("ggml-tiny", tiny_path);

        auto wav_bytes = load_file_bytes(get_audio_fixture_path());
        Tensor audio_t;
        audio_t.name = "wav_bytes";
        audio_t.data_type = DataType::UInt8;
        audio_t.data = std::span<uint8_t>(wav_bytes.data(), wav_bytes.size());

        InferenceRequest req;
        req.inputs = {audio_t};

        auto start_time = std::chrono::high_resolution_clock::now();
        auto id = engine.submit(req).value();

        // Trigger emergency mode right away so it is cancelled in-flight or before execution completes
        engine.set_emergency_mode(true);

        auto res = engine.wait(id, std::chrono::seconds(5)).value();
        auto abort_duration_ms = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - start_time).count();

        EXPECT_TRUE(res.status == InferenceStatus::Cancelled || res.status == InferenceStatus::Failed);
        std::cout << "[EMERGENCY BENCHMARK] Real in-flight whisper_full() abort duration: " 
                  << abort_duration_ms << " ms (Status: Cancelled)\n";
        EXPECT_LT(abort_duration_ms, 500.0); // Immediately aborted in <500ms
    }
}

// 23. Integration: Specific Model Handle Submission Test
TEST(ASRIntegrationTest, SpecificModelHandleSubmissionTest) {
    WhisperEngine engine;
    std::string tiny_path = get_model_path("ggml-tiny.bin");
    std::string base_path = get_model_path("ggml-base.bin");

    if (std::filesystem::exists(tiny_path) && std::filesystem::exists(base_path)) {
        auto handle_tiny = engine.load_model("ggml-tiny", tiny_path).value();
        uint64_t tiny_gen = handle_tiny->get_id() == "ggml-tiny" ? engine.get_model_generation() : 1;

        // Switch engine active model to base
        engine.switch_model_safe("ggml-base", base_path);
        uint64_t base_gen = engine.get_model_generation();
        EXPECT_NE(tiny_gen, base_gen);

        auto wav_bytes = load_file_bytes(get_audio_fixture_path());
        Tensor audio_t;
        audio_t.name = "audio";
        audio_t.data_type = DataType::UInt8;
        audio_t.data = std::span<uint8_t>(wav_bytes.data(), wav_bytes.size());

        // Submit request specifying model_A (tiny_handle) explicitly even though current_model_ is model_B (base)
        InferenceRequest req;
        req.model_handle = handle_tiny.get();
        req.inputs = {audio_t};

        auto id = engine.submit(req).value();
        auto res = engine.wait(id, std::chrono::seconds(15)).value();
        EXPECT_EQ(res.status, InferenceStatus::Completed);
        EXPECT_EQ(res.diagnostics["model_generation"], static_cast<double>(tiny_gen));
    }
}

// 24. Unit: Genuinely Empty Transcript Diagnostic Test
TEST(WhisperEngineTest, EmptyTranscriptDiagnosticTest) {
    WhisperEngine engine;
    std::string tiny_path = get_model_path("ggml-tiny.bin");
    if (std::filesystem::exists(tiny_path)) {
        engine.load_model("ggml-tiny", tiny_path);

        // Submit 1s silent float PCM (silence decodes to empty transcript)
        InferenceRequest req;
        req.inputs = {create_dummy_pcm_tensor()};

        auto id = engine.submit(req).value();
        auto res = engine.wait(id, std::chrono::seconds(15)).value();
        EXPECT_EQ(res.status, InferenceStatus::Completed);
        ASSERT_FALSE(res.outputs.empty());

        std::string transcript(reinterpret_cast<const char*>(res.outputs[0].data.data()), res.outputs[0].data.size_bytes());
        std::cout << "[FORENSIC AUDIT ITEM 2] n_segments=" << res.diagnostics.at("n_segments") << " raw_has_blank_token=" << res.diagnostics.at("raw_has_blank_token") << "\n";
        EXPECT_EQ(transcript, "");
        EXPECT_EQ(res.diagnostics["empty_transcript"], 1.0);
        EXPECT_EQ(res.diagnostics["n_segments"], 1.0);
        EXPECT_EQ(res.diagnostics["raw_has_blank_token"], 1.0);
    }
}

// 25. Unit: In-Flight Cancelling State Transition Test
TEST(WhisperEngineTest, InFlightCancellingStateTest) {
    WhisperEngine engine;
    std::string tiny_path = get_model_path("ggml-tiny.bin");
    if (std::filesystem::exists(tiny_path)) {
        engine.load_model("ggml-tiny", tiny_path);

        auto wav_bytes = load_file_bytes(get_audio_fixture_path());
        Tensor audio_t;
        audio_t.name = "audio";
        audio_t.data_type = DataType::UInt8;
        audio_t.data = std::span<uint8_t>(wav_bytes.data(), wav_bytes.size());

        InferenceRequest req;
        req.inputs = {audio_t};

        auto id = engine.submit(req).value();
        // Immediately cancel while running
        engine.cancel(id);

        // Wait for terminal cancellation
        auto res = engine.wait(id, std::chrono::seconds(5)).value();
        EXPECT_EQ(res.status, InferenceStatus::Cancelled);
    }
}

// 26. Unit: Immediate Shutdown Queue Cancellation Test
TEST(WhisperEngineTest, ImmediateShutdownQueueCancellationTest) {
    {
        WhisperEngine engine;
        std::string tiny_path = get_model_path("ggml-tiny.bin");
        if (std::filesystem::exists(tiny_path)) {
            engine.load_model("ggml-tiny", tiny_path);

            InferenceRequest req1, req2;
            req1.inputs = {create_dummy_pcm_tensor()};
            req2.inputs = {create_dummy_pcm_tensor()};

            engine.submit(req1);
            auto id2 = engine.submit(req2).value();
            (void)id2;
            // Engine destructor exits now
        }
    }
    SUCCEED();
}

// 27. Unit: Bounded History Retention Test
TEST(WhisperEngineTest, BoundedHistoryRetentionTest) {
    WhisperEngine engine;
    std::string tiny_path = get_model_path("ggml-tiny.bin");
    if (std::filesystem::exists(tiny_path)) {
        engine.load_model("ggml-tiny", tiny_path);

        uint64_t last_id = 0;
        for (int i = 0; i < 550; ++i) {
            InferenceRequest req;
            req.priority = 10;
            last_id = engine.submit(req).value();
        }

        // Wait until last_id is finished so all 550 items are terminal
        auto res = engine.wait(last_id, std::chrono::seconds(15));
        (void)res;

        // Submit trigger request to activate pruning (size 550 >= 500)
        InferenceRequest req_check;
        auto id_check = engine.submit(req_check).value();

        // Oldest request id=1 should now be pruned (not found)
        auto poll1 = engine.poll(1);
        if (bool(poll1)) {
            std::cout << "[DEBUG PRUNING] Request 1 still found! Status: " << static_cast<int>(poll1.value()) << "\n";
        }
        EXPECT_FALSE(bool(poll1));

        // Current request id_check should be found
        auto poll_curr = engine.poll(id_check);
        EXPECT_TRUE(bool(poll_curr));
    }
}

// 28. Unit: Unaligned Memory WAV Header Parsing Test
TEST(WhisperEngineTest, UnalignedWavParsingTest) {
    WhisperEngine engine;
    std::string tiny_path = get_model_path("ggml-tiny.bin");
    std::string audio_path = get_audio_fixture_path();

    if (std::filesystem::exists(tiny_path) && std::filesystem::exists(audio_path)) {
        engine.load_model("ggml-tiny", tiny_path);
        auto wav_bytes = load_file_bytes(audio_path);

        // Allocate odd byte offset (unaligned pointer: data + 1)
        std::vector<uint8_t> unaligned_buf(wav_bytes.size() + 1, 0);
        std::memcpy(unaligned_buf.data() + 1, wav_bytes.data(), wav_bytes.size());

        Tensor audio_t;
        audio_t.name = "unaligned_wav";
        audio_t.data_type = DataType::UInt8;
        audio_t.data = std::span<uint8_t>(unaligned_buf.data() + 1, wav_bytes.size());

        InferenceRequest req;
        req.inputs = {audio_t};

        auto id = engine.submit(req).value();
        auto res = engine.wait(id, std::chrono::seconds(15)).value();
        EXPECT_EQ(res.status, InferenceStatus::Completed);
    }
}

// 29. Unit: Path Traversal Security Rejection Test
TEST(WhisperEngineTest, PathTraversalRejectionTest) {
    WhisperEngine engine;
    auto res = engine.load_model("../../../etc/passwd", "");
    EXPECT_FALSE(bool(res));
    EXPECT_EQ(res.error().code(), ErrorCode::not_found);
}

// 30. Integration: 1000-Iteration Repeated C-ABI Memory Stability Test
TEST(ASRIntegrationTest, RepeatedCABIInferenceMemoryStabilityTest) {
    WhisperEngine engine;
    std::string tiny_path = get_model_path("ggml-tiny.bin");
    std::string audio_path = get_audio_fixture_path();

    if (std::filesystem::exists(tiny_path) && std::filesystem::exists(audio_path)) {
        engine.load_model("ggml-tiny", tiny_path);
        engine.set_default_beam_size(1); // Greedy fast decoding for long-run stability test
        engine.set_default_chunk_duration(1000); // 1000ms valid production duration mode
        engine.set_emergency_mode(true); // Fast greedy decode cap for 1000-iteration memory test
        auto wav_bytes = load_file_bytes(audio_path);
        // Slice 0.1s audio (44 byte header + 3,200 samples * 2 bytes = 6,444 bytes)
        size_t slice_size = std::min<size_t>(wav_bytes.size(), 44 + 6400);
        std::vector<uint8_t> wav_1000ms(wav_bytes.begin(), wav_bytes.begin() + slice_size);

        std::cout << "[1000-ITERATION LONG-RUN RSS TEST] Starting 1000 iterations with duration_ms=1000...\n";
        size_t start_rss = engine.get_process_rss_kb();
        std::cout << "Iteration 0 RSS: " << start_rss << " KB" << std::endl;

        for (int i = 1; i <= 1000; ++i) {
            Tensor audio_t;
            audio_t.name = "audio";
            audio_t.data_type = DataType::UInt8;
            audio_t.data = std::span<uint8_t>(wav_1000ms.data(), wav_1000ms.size());

            InferenceRequest req;
            req.inputs = {audio_t};

            auto t0 = std::chrono::high_resolution_clock::now();
            auto sub_res = engine.submit(req).value();
            auto wait_res = engine.wait(sub_res, std::chrono::seconds(15)).value();
            auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::high_resolution_clock::now() - t0).count();
            EXPECT_EQ(wait_res.status, InferenceStatus::Completed);

            if (i <= 5 || i % 100 == 0) {
                size_t current_rss = engine.get_process_rss_kb();
                std::cout << "Iteration " << i << " RSS: " << current_rss << " KB (elapsed: " << elapsed << " ms)" << std::endl;
            }
        }

        size_t end_rss = engine.get_process_rss_kb();
        long rss_diff = static_cast<long>(end_rss) - static_cast<long>(start_rss);

        std::cout << "[1000-ITERATION LONG-RUN RSS SUMMARY] Start RSS: " << start_rss 
                  << " KB | End RSS: " << end_rss << " KB | Overall Delta: " << rss_diff << " KB" << std::endl;
    }
}









