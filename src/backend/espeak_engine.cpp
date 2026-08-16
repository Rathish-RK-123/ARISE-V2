#include "arise/backend/espeak_engine.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <dlfcn.h>
#include <limits>

namespace arise::backend {
namespace {
using SynthCallback = int (*)(short*, int, void*);
using InitializeFn = int (*)(int, int, const char*, int);
using SetVoiceFn = int (*)(const char*);
using SetCallbackFn = SynthCallback (*)(SynthCallback);
using SetParameterFn = int (*)(int, int, int);
using SynthFn = int (*)(const void*, size_t, unsigned int, int, unsigned int, unsigned int, unsigned int*, void*);
using SynchronizeFn = int (*)();
using CancelFn = int (*)();

constexpr int kAudioOutputRetrieval = 1;
constexpr unsigned int kCharactersUtf8 = 1U;
constexpr int kOk = 0;
constexpr int kRateParameter = 1; // espeakRATE in the public eSpeak NG API.
constexpr int kMinimumSpeechRate = 80;
constexpr int kMaximumSpeechRate = 450;

std::mutex g_synthesis_mutex;
std::mutex g_callback_mutex;
std::once_flag g_runtime_initialization;
void* g_runtime_library = nullptr;
std::string g_runtime_error;
std::vector<int16_t>* g_pcm_sink = nullptr;
std::atomic<bool>* g_cancelled = nullptr;

int collect_pcm(short* samples, int count, void*) {
    std::lock_guard lock(g_callback_mutex);
    if (samples != nullptr && count > 0 && g_pcm_sink != nullptr) {
        g_pcm_sink->insert(g_pcm_sink->end(), samples, samples + count);
    }
    return g_cancelled != nullptr && g_cancelled->load() ? 1 : 0;
}

template <typename Function>
Function load_symbol(void* library, const char* name) {
    return reinterpret_cast<Function>(dlsym(library, name));
}

std::string input_text(const InferenceRequest& request) {
    if (request.inputs.empty()) return {};
    const Tensor& input = request.inputs.front();
    if (input.data_type != DataType::UInt8 || input.data.empty()) return {};
    const auto* bytes = reinterpret_cast<const char*>(input.data.data());
    return std::string(bytes, bytes + input.data.size_bytes());
}
} // namespace

ESpeakEngine::ESpeakEngine() : worker_thread_(&ESpeakEngine::worker_loop, this) {}

ESpeakEngine::~ESpeakEngine() {
    {
        std::lock_guard lock(queue_mutex_);
        worker_running_ = false;
        for (const auto& item : request_queue_) {
            item->cancelled = true;
            item->status = InferenceStatus::Cancelled;
            item->result.status = InferenceStatus::Cancelled;
            item->result.error = Error(ErrorCode::cancelled, "TTS engine shutdown");
            item->cv.notify_all();
        }
        request_queue_.clear();
    }
    queue_cv_.notify_all();
    if (worker_thread_.joinable()) worker_thread_.join();
    // eSpeak NG retains process-global worker state after espeak_Initialize().
    // Closing the DSO here caused a use-after-dlclose crash when a subsequent
    // engine instance synthesized speech, so its runtime is process-lifetime.
}

BackendCapabilities ESpeakEngine::get_capabilities() const {
    BackendCapabilities caps;
    caps.supports_async = true;
    caps.supports_streaming = false;
    caps.supports_batching = false;
    caps.supports_quantization = false;
    caps.supported_tensor_formats = {"UTF8_TEXT", "PCM_F32"};
    caps.supported_precisions = {DataType::UInt8, DataType::Float32};
    caps.supported_devices = {"CPU"};
    return caps;
}

Result<void> ESpeakEngine::initialize_runtime() {
    if (initialized_.load()) return {};
    std::call_once(g_runtime_initialization, [] {
        g_runtime_library = dlopen("libespeak-ng.so.1", RTLD_NOW | RTLD_LOCAL);
        if (g_runtime_library == nullptr) {
            g_runtime_error = "eSpeak NG runtime is unavailable";
            return;
        }
        const auto initialize = load_symbol<InitializeFn>(g_runtime_library, "espeak_Initialize");
        const auto set_callback = load_symbol<SetCallbackFn>(g_runtime_library, "espeak_SetSynthCallback");
        if (initialize == nullptr || set_callback == nullptr) {
            g_runtime_error = "eSpeak NG lacks required synthesis symbols";
            return;
        }
        int sample_rate = initialize(kAudioOutputRetrieval, 0, nullptr, 0);
        (void)sample_rate; // eSpeak NG initializes or reuses existing process context
        set_callback(collect_pcm);
    });
    if (g_runtime_library == nullptr) {
        return Error(g_runtime_error.empty() ? ErrorCode::runtime_execution_failure : ErrorCode::not_found,
                     g_runtime_error.empty() ? "eSpeak NG initialization failed" : g_runtime_error);
    }
    library_ = g_runtime_library;
    initialized_ = true;
    return {};
}

Result<std::unique_ptr<IModelHandle>> ESpeakEngine::load_model(const std::string& model_id, const std::string& model_path) {
    (void)model_path;
    if (model_id.empty() || model_id.find("..") != std::string::npos) {
        return Error(ErrorCode::invalid_argument, "eSpeak voice IDs must be canonical");
    }
    auto initialized = initialize_runtime();
    if (!initialized) return initialized.error();
    const auto set_voice = load_symbol<SetVoiceFn>(library_, "espeak_SetVoiceByName");
    if (set_voice == nullptr || set_voice(model_id.c_str()) != kOk) {
        return Error(ErrorCode::not_found, "eSpeak voice is unavailable: " + model_id);
    }
    return std::unique_ptr<IModelHandle>(std::make_unique<ESpeakModelHandle>(model_id));
}

Result<void> ESpeakEngine::set_speech_rate(int words_per_minute) {
    if (words_per_minute < kMinimumSpeechRate || words_per_minute > kMaximumSpeechRate) {
        return Error(ErrorCode::invalid_argument, "eSpeak speech rate must be between " +
            std::to_string(kMinimumSpeechRate) + " and " + std::to_string(kMaximumSpeechRate) + " words per minute");
    }
    speech_rate_wpm_.store(words_per_minute);
    return {};
}

int ESpeakEngine::speech_rate() const {
    return speech_rate_wpm_.load();
}

Result<uint64_t> ESpeakEngine::submit(InferenceRequest request) {
    std::lock_guard lock(queue_mutex_);
    if (request.request_id == 0) request.request_id = next_request_id_++;
    if (request.model_handle == nullptr || dynamic_cast<ESpeakModelHandle*>(request.model_handle) == nullptr) {
        return Error(ErrorCode::invalid_argument, "TTS requires an eSpeak voice handle");
    }
    const uint64_t id = request.request_id;
    auto item = std::make_shared<RequestItem>();
    item->request = std::move(request);
    item->result.request_id = id;
    all_requests_[id] = item;
    const auto position = std::upper_bound(request_queue_.begin(), request_queue_.end(), item,
        [](const auto& a, const auto& b) { return a->request.priority > b->request.priority; });
    request_queue_.insert(position, item);
    queue_cv_.notify_one();
    return id;
}

Result<InferenceStatus> ESpeakEngine::poll(uint64_t request_id) {
    std::lock_guard lock(queue_mutex_);
    const auto it = all_requests_.find(request_id);
    if (it == all_requests_.end()) return Error(ErrorCode::not_found, "TTS request not found");
    return it->second->status;
}

Result<InferenceResult> ESpeakEngine::wait(uint64_t request_id, std::chrono::milliseconds timeout) {
    std::unique_lock lock(queue_mutex_);
    const auto it = all_requests_.find(request_id);
    if (it == all_requests_.end()) return Error(ErrorCode::not_found, "TTS request not found");
    const auto item = it->second;
    const auto done = [&] { return item->status == InferenceStatus::Completed || item->status == InferenceStatus::Failed || item->status == InferenceStatus::Cancelled; };
    if (!done() && timeout == std::chrono::milliseconds::max()) item->cv.wait(lock, done);
    else if (!done() && !item->cv.wait_for(lock, timeout, done)) {
        InferenceResult result;
        result.request_id = request_id;
        result.status = InferenceStatus::Timeout;
        result.error = Error(ErrorCode::timeout, "TTS request timed out");
        return result;
    }
    return item->result;
}

Result<void> ESpeakEngine::cancel(uint64_t request_id) {
    std::lock_guard lock(queue_mutex_);
    const auto it = all_requests_.find(request_id);
    if (it == all_requests_.end()) return Error(ErrorCode::not_found, "TTS request not found");
    const auto item = it->second;
    item->cancelled = true;
    if (item->status == InferenceStatus::Pending) {
        item->status = InferenceStatus::Cancelled;
        item->result.status = InferenceStatus::Cancelled;
        item->result.error = Error(ErrorCode::cancelled, "TTS request cancelled before execution");
        request_queue_.erase(std::remove(request_queue_.begin(), request_queue_.end(), item), request_queue_.end());
    }
    item->cv.notify_all();
    return {};
}

Result<InferenceResult> ESpeakEngine::get_result(uint64_t request_id) { return wait(request_id, std::chrono::milliseconds(0)); }

void ESpeakEngine::worker_loop() {
    while (worker_running_) {
        std::shared_ptr<RequestItem> item;
        {
            std::unique_lock lock(queue_mutex_);
            queue_cv_.wait(lock, [&] { return !request_queue_.empty() || !worker_running_; });
            if (!worker_running_ && request_queue_.empty()) return;
            item = request_queue_.front();
            request_queue_.erase(request_queue_.begin());
            if (item->cancelled) continue;
            item->status = InferenceStatus::Running;
            item->result.status = InferenceStatus::Running;
        }
        const auto start = std::chrono::steady_clock::now();
        const std::string text = input_text(item->request);
        auto* handle = static_cast<ESpeakModelHandle*>(item->request.model_handle);
        auto initialized = initialize_runtime();
        const auto set_voice = library_ ? load_symbol<SetVoiceFn>(library_, "espeak_SetVoiceByName") : nullptr;
        const auto set_callback = library_ ? load_symbol<SetCallbackFn>(library_, "espeak_SetSynthCallback") : nullptr;
        const auto set_parameter = library_ ? load_symbol<SetParameterFn>(library_, "espeak_SetParameter") : nullptr;
        const auto synth = library_ ? load_symbol<SynthFn>(library_, "espeak_Synth") : nullptr;
        const auto synchronize = library_ ? load_symbol<SynchronizeFn>(library_, "espeak_Synchronize") : nullptr;
        std::vector<int16_t> pcm;
        int voice_result = -1;
        int rate_result = -1;
        int synth_result = -1;
        int synchronize_result = -1;
        {
            std::lock_guard synthesis_lock(g_synthesis_mutex);
            {
                std::lock_guard callback_lock(g_callback_mutex);
                g_pcm_sink = &pcm;
                g_cancelled = &item->cancelled;
            }
            if (set_callback != nullptr) {
                set_callback(collect_pcm);
            }
            voice_result = set_voice != nullptr ? set_voice(handle->get_id().c_str()) : -1;
            rate_result = voice_result == kOk && set_parameter != nullptr
                ? set_parameter(kRateParameter, speech_rate_wpm_.load(), 0)
                : -1;
            synth_result = voice_result == kOk && rate_result == kOk && synth != nullptr
                ? synth(text.c_str(), text.size() + 1, 0, kCharactersUtf8, 0, kCharactersUtf8, nullptr, nullptr)
                : -1;
            synchronize_result = synth_result == kOk && synchronize != nullptr ? synchronize() : -1;
            {
                std::lock_guard callback_lock(g_callback_mutex);
                g_pcm_sink = nullptr;
                g_cancelled = nullptr;
            }
        }
        const bool valid = initialized && !text.empty() && voice_result == kOk && rate_result == kOk && synth_result == kOk && synchronize_result == kOk;
        const double latency_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();

        std::lock_guard lock(queue_mutex_);
        if (item->cancelled) {
            item->status = InferenceStatus::Cancelled;
            item->result.status = InferenceStatus::Cancelled;
            item->result.error = Error(ErrorCode::cancelled, "TTS synthesis cancelled");
        } else if (!valid || pcm.empty()) {
            item->status = InferenceStatus::Failed;
            item->result.status = InferenceStatus::Failed;
            item->result.error = Error(ErrorCode::runtime_execution_failure,
                "eSpeak NG synthesis failed (voice=" + std::to_string(voice_result) +
                ", rate=" + std::to_string(rate_result) + ", synth=" + std::to_string(synth_result) + ", synchronize=" + std::to_string(synchronize_result) +
                ", pcm=" + std::to_string(pcm.size()) + ")");
        } else {
            auto bytes = std::make_shared<std::vector<uint8_t>>(pcm.size() * sizeof(float));
            auto* samples = reinterpret_cast<float*>(bytes->data());
            for (size_t i = 0; i < pcm.size(); ++i) {
                samples[i] = static_cast<float>(pcm[i]) / 32768.0f;
            }
            Tensor output;
            output.name = "audio_pcm_f32";
            output.shape = {1, static_cast<int64_t>(pcm.size())};
            output.data_type = DataType::Float32;
            output.data = std::span<uint8_t>(bytes->data(), bytes->size());
            output.owning_buffer = bytes;
            item->status = InferenceStatus::Completed;
            item->result.status = InferenceStatus::Completed;
            item->result.outputs = {std::move(output)};
            item->result.latency_ms = latency_ms;
            item->result.diagnostics["latency_ms"] = latency_ms;
            item->result.diagnostics["sample_rate_hz"] = 22050.0;
            item->result.diagnostics["pcm_samples"] = static_cast<double>(pcm.size());
            item->result.diagnostics["speech_rate_wpm"] = static_cast<double>(speech_rate_wpm_.load());
        }
        item->cv.notify_all();
    }
}

} // namespace arise::backend
