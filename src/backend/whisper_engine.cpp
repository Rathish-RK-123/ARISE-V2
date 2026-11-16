#include "arise/backend/whisper_engine.hpp"
#include "whisper.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <system_error>

namespace arise {
namespace backend {

namespace {

bool is_regular_model_file(const std::filesystem::path& path) {
    std::error_code error;
    return std::filesystem::is_regular_file(path, error) && !error;
}

} // namespace

void WhisperContextDeleter::operator()(struct whisper_context* ctx) const {
    if (ctx) {
        whisper_free(ctx);
    }
}

WhisperEngine::WhisperEngine() {
    worker_thread_ = std::thread(&WhisperEngine::worker_loop, this);
}

WhisperEngine::~WhisperEngine() {
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        worker_running_ = false;
        for (auto& item : request_queue_) {
            item->cancelled = true;
            item->status = InferenceStatus::Cancelled;
            item->result.status = InferenceStatus::Cancelled;
            item->result.error = Error(ErrorCode::cancelled, "Engine shutdown");
            item->cv.notify_all();
        }
        request_queue_.clear();
    }
    queue_cv_.notify_all();
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
}

BackendCapabilities WhisperEngine::get_capabilities() const {
    BackendCapabilities caps;
    caps.supports_async = true;
    caps.supports_streaming = false;
    caps.supports_batching = false;
    caps.supports_quantization = true;
    caps.supported_tensor_formats = {"1D_PCM", "WAV_PCM16K"};
    caps.supported_precisions = {DataType::Float32, DataType::UInt8};
    caps.supported_devices = {"CPU"};
    return caps;
}

std::string WhisperEngine::resolve_model_path(const std::string& model_id, const std::string& provided_path) const {
    if (model_id.find("..") != std::string::npos) {
        return "";
    }
    if (!provided_path.empty() && is_regular_model_file(provided_path)) {
        return provided_path;
    }
    if (const char* env_dir = std::getenv("ARISE_MODEL_DIR")) {
        std::filesystem::path p = std::filesystem::path(env_dir) / (model_id + ".bin");
        if (is_regular_model_file(p)) return p.string();
    }
    std::filesystem::path p1 = std::filesystem::path("/etc/arise/models") / (model_id + ".bin");
    if (is_regular_model_file(p1)) return p1.string();

    std::filesystem::path p2 = std::filesystem::path("./models") / (model_id + ".bin");
    if (is_regular_model_file(p2)) return p2.string();

    std::filesystem::path p3 = std::filesystem::path("./models") / (model_id.rfind("ggml-", 0) == 0 ? model_id + ".bin" : "ggml-" + model_id + ".bin");
    if (is_regular_model_file(p3)) return p3.string();

    std::filesystem::path p4 = std::filesystem::path("build/_deps/whispercpp_sdk-src/models") / (model_id.rfind("ggml-", 0) == 0 ? model_id + ".bin" : "ggml-" + model_id + ".bin");
    if (is_regular_model_file(p4)) return p4.string();

    return provided_path;
}

Result<std::unique_ptr<IModelHandle>> WhisperEngine::load_model(const std::string& model_id, 
                                                               const std::string& provided_path) {
    if (model_id.empty()) {
        return Error(ErrorCode::invalid_argument, "Model ID cannot be empty");
    }

    std::string full_path = resolve_model_path(model_id, provided_path);
    if (!is_regular_model_file(full_path)) {
        return Error(ErrorCode::not_found, "Model file not found: " + full_path);
    }

    // Allocate & initialize model completely OUTSIDE model_mutex_
    whisper_context_params cparams = whisper_context_default_params();
    cparams.use_gpu = false;

    struct whisper_context* ctx = whisper_init_from_file_with_params(full_path.c_str(), cparams);
    if (!ctx) {
        return Error(ErrorCode::invalid_argument, "whisper_init_from_file_with_params failed for: " + full_path);
    }

    uint64_t gen = global_model_generation_.fetch_add(1) + 1;
    int beam_size = default_beam_size_.load();

    auto shared_handle = std::make_shared<WhisperModelHandle>(model_id, full_path, ctx, gen, 512, beam_size);

    {
        std::lock_guard<std::mutex> lock(model_mutex_);
        current_model_ = shared_handle;
    }

    auto returned_handle = std::make_unique<WhisperModelHandle>(model_id, full_path, shared_handle->get_shared_ctx(), gen, 512, beam_size);
    return Result<std::unique_ptr<IModelHandle>>(std::move(returned_handle));
}

Result<void> WhisperEngine::switch_model_safe(const std::string& model_id, const std::string& model_path) {
    std::string full_path = resolve_model_path(model_id, model_path);
    if (!is_regular_model_file(full_path)) {
        return Error(ErrorCode::not_found, "Model file not found for switch: " + full_path);
    }

    // 1. Allocate & validate candidate model OUTSIDE mutex
    whisper_context_params cparams = whisper_context_default_params();
    cparams.use_gpu = false;

    struct whisper_context* candidate_ctx = whisper_init_from_file_with_params(full_path.c_str(), cparams);
    if (!candidate_ctx) {
        return Error(ErrorCode::invalid_argument, "Candidate model init failed for switch: " + full_path);
    }

    uint64_t new_gen = global_model_generation_.fetch_add(1) + 1;
    auto new_handle = std::make_shared<WhisperModelHandle>(model_id, full_path, candidate_ctx, new_gen, 512, default_beam_size_.load());

    // 2. Lock mutex only for publication pointer swap
    {
        std::lock_guard<std::mutex> lock(model_mutex_);
        current_model_ = new_handle;
    }

    return {};
}

void WhisperEngine::set_default_beam_size(int beam_size) {
    default_beam_size_.store(beam_size);
}

void WhisperEngine::set_default_chunk_duration(int duration_ms) {
    default_chunk_duration_ms_.store(duration_ms);
}

void WhisperEngine::set_emergency_mode(bool emergency) {
    emergency_mode_.store(emergency);
    if (emergency) {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        for (auto& [id, item] : all_requests_) {
            if (item->request.priority < 50) {
                item->cancelled = true;
                if (item->status == InferenceStatus::Pending) {
                    item->status = InferenceStatus::Cancelled;
                    item->result.status = InferenceStatus::Cancelled;
                    item->result.error = Error(ErrorCode::cancelled, "Cancelled due to EMERGENCY state");
                    item->cv.notify_all();
                }
            }
        }
    }
}

std::string WhisperEngine::get_active_model_id() const {
    std::lock_guard<std::mutex> lock(model_mutex_);
    if (current_model_) return current_model_->get_id();
    return "NO_MODEL";
}

uint64_t WhisperEngine::get_model_generation() const {
    std::lock_guard<std::mutex> lock(model_mutex_);
    if (current_model_) return current_model_->get_generation();
    return 0;
}

std::string WhisperEngine::get_backend_state() const {
    std::lock_guard<std::mutex> lock(model_mutex_);
    if (current_model_ && current_model_->get_ctx()) return "MODEL_READY";
    return "NO_MODEL";
}

int WhisperEngine::get_current_beam_size() const {
    return default_beam_size_.load();
}

int WhisperEngine::get_current_chunk_duration() const {
    return default_chunk_duration_ms_.load();
}

size_t WhisperEngine::get_process_rss_kb() const {
    std::ifstream statm("/proc/self/statm");
    if (statm.is_open()) {
        size_t size_pages = 0, rss_pages = 0;
        if (statm >> size_pages >> rss_pages) {
            long page_size_kb = sysconf(_SC_PAGESIZE) / 1024;
            return rss_pages * page_size_kb;
        }
    }
    return 0;
}

size_t WhisperEngine::get_all_requests_count() const {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    return all_requests_.size();
}

Result<uint64_t> WhisperEngine::submit(InferenceRequest request) {
    std::lock_guard<std::mutex> q_lock(queue_mutex_);

    if (request.request_id == 0) {
        request.request_id = next_request_id_++;
    }

    uint64_t id = request.request_id;
    auto item = std::make_shared<RequestItem>();
    item->request = std::move(request);
    item->status = InferenceStatus::Pending;
    item->result.request_id = id;
    item->result.status = InferenceStatus::Pending;

    // Capture request-scoped configuration snapshot
    {
        std::lock_guard<std::mutex> m_lock(model_mutex_);
        if (request.model_handle) {
            auto* target = dynamic_cast<WhisperModelHandle*>(request.model_handle);
            if (target && target->get_ctx()) {
                item->snapshot.model_handle = std::make_shared<WhisperModelHandle>(
                    target->get_id(), target->get_path(), target->get_shared_ctx(),
                    target->get_generation(), 512, default_beam_size_.load());
                item->snapshot.model_generation = target->get_generation();
            }
        }
        if (!item->snapshot.model_handle) {
            item->snapshot.model_handle = current_model_;
            if (current_model_) {
                item->snapshot.model_generation = current_model_->get_generation();
            }
        }
    }
    item->snapshot.beam_size = default_beam_size_.load();
    item->snapshot.duration_ms = default_chunk_duration_ms_.load();
    item->snapshot.emergency_mode = emergency_mode_.load();
    // Bounded history retention policy
    if (all_requests_.size() >= 500) {
        std::vector<uint64_t> to_remove;
        for (const auto& [req_id, req_item] : all_requests_) {
            if (req_item->status == InferenceStatus::Completed ||
                req_item->status == InferenceStatus::Failed ||
                req_item->status == InferenceStatus::Cancelled) {
                to_remove.push_back(req_id);
            }
        }
        std::sort(to_remove.begin(), to_remove.end());
        size_t target_size = 400;
        if (all_requests_.size() > target_size) {
            size_t num_erase = std::min(to_remove.size(), all_requests_.size() - target_size);
            for (size_t i = 0; i < num_erase; ++i) {
                all_requests_.erase(to_remove[i]);
            }
        }
    }

    all_requests_[id] = item;

    auto it = std::upper_bound(request_queue_.begin(), request_queue_.end(), item,
        [](const std::shared_ptr<RequestItem>& a, const std::shared_ptr<RequestItem>& b) {
            return a->request.priority > b->request.priority;
        });
    request_queue_.insert(it, item);

    queue_cv_.notify_one();
    return id;
}

Result<InferenceStatus> WhisperEngine::poll(uint64_t request_id) {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    auto it = all_requests_.find(request_id);
    if (it == all_requests_.end()) {
        return Error(ErrorCode::not_found, "Request ID not found: " + std::to_string(request_id));
    }
    return it->second->status;
}

Result<InferenceResult> WhisperEngine::wait(uint64_t request_id, std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(queue_mutex_);
    auto it = all_requests_.find(request_id);
    if (it == all_requests_.end()) {
        return Error(ErrorCode::not_found, "Request ID not found: " + std::to_string(request_id));
    }

    auto item = it->second;
    if (item->status == InferenceStatus::Completed || item->status == InferenceStatus::Failed || item->status == InferenceStatus::Cancelled) {
        return item->result;
    }

    if (timeout == std::chrono::milliseconds::max()) {
        item->cv.wait(lock, [&]() {
            return item->status == InferenceStatus::Completed || item->status == InferenceStatus::Failed || item->status == InferenceStatus::Cancelled;
        });
    } else {
        bool ok = item->cv.wait_for(lock, timeout, [&]() {
            return item->status == InferenceStatus::Completed || item->status == InferenceStatus::Failed || item->status == InferenceStatus::Cancelled;
        });
        if (!ok) {
            InferenceResult res;
            res.request_id = request_id;
            res.status = InferenceStatus::Timeout;
            res.error = Error(ErrorCode::timeout, "ASR inference request timed out");
            return res;
        }
    }

    return item->result;
}

Result<void> WhisperEngine::cancel(uint64_t request_id) {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    auto it = all_requests_.find(request_id);
    if (it == all_requests_.end()) {
        return Error(ErrorCode::not_found, "Request ID not found: " + std::to_string(request_id));
    }

    auto item = it->second;
    item->cancelled = true;
    if (item->status == InferenceStatus::Pending) {
        item->status = InferenceStatus::Cancelled;
        item->result.status = InferenceStatus::Cancelled;
        item->result.error = Error(ErrorCode::cancelled, "Request cancelled before execution");
        auto q_it = std::find(request_queue_.begin(), request_queue_.end(), item);
        if (q_it != request_queue_.end()) {
            request_queue_.erase(q_it);
        }
    } else if (item->status == InferenceStatus::Running) {
        item->status = InferenceStatus::Cancelling;
        item->result.status = InferenceStatus::Cancelling;
        item->result.error = Error(ErrorCode::cancelled, "ASR execution cancellation requested");
    }
    item->cv.notify_all();
    return {};
}

Result<InferenceResult> WhisperEngine::get_result(uint64_t request_id) {
    return wait(request_id, std::chrono::milliseconds(0));
}

namespace {
    inline uint16_t read_u16_le(const uint8_t* p) {
        return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
    }

    inline uint32_t read_u32_le(const uint8_t* p) {
        return static_cast<uint32_t>(p[0]) |
              (static_cast<uint32_t>(p[1]) << 8) |
              (static_cast<uint32_t>(p[2]) << 16) |
              (static_cast<uint32_t>(p[3]) << 24);
    }

    inline int16_t read_i16_le(const uint8_t* p) {
        uint16_t u = read_u16_le(p);
        int16_t s;
        std::memcpy(&s, &u, sizeof(s));
        return s;
    }

    // Parse RIFF chunks without casting unaligned bytes to native integer types.  WAV
    // chunks are allowed to be reordered and odd-sized chunks carry a padding byte.
    Result<std::vector<float>> parse_wav_pcm16k_mono(const uint8_t* data, size_t size) {
        if (size < 12) {
            return Error(ErrorCode::invalid_argument, "WAV buffer too small for RIFF header");
        }
        if (std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0) {
            return Error(ErrorCode::invalid_argument, "Invalid RIFF/WAVE header");
        }

        uint16_t audio_format = 0;
        uint16_t num_channels = 0;
        uint32_t sample_rate = 0;
        uint16_t bits_per_sample = 0;
        const uint8_t* pcm_data = nullptr;
        size_t pcm_bytes = 0;
        bool have_fmt = false;

        size_t offset = 12;
        while (offset + 8 <= size) {
            const uint8_t* chunk = data + offset;
            const uint32_t chunk_size = read_u32_le(chunk + 4);
            const size_t payload_offset = offset + 8;
            if (chunk_size > size - payload_offset) {
                return Error(ErrorCode::invalid_argument, "WAV chunk exceeds buffer bounds");
            }

            if (std::memcmp(chunk, "fmt ", 4) == 0) {
                if (chunk_size < 16) {
                    return Error(ErrorCode::invalid_argument, "WAV fmt chunk is too small");
                }
                audio_format = read_u16_le(data + payload_offset);
                num_channels = read_u16_le(data + payload_offset + 2);
                sample_rate = read_u32_le(data + payload_offset + 4);
                bits_per_sample = read_u16_le(data + payload_offset + 14);
                have_fmt = true;
            } else if (std::memcmp(chunk, "data", 4) == 0) {
                pcm_data = data + payload_offset;
                pcm_bytes = chunk_size;
            }

            const size_t padded_chunk_size = static_cast<size_t>(chunk_size) + (chunk_size & 1U);
            if (padded_chunk_size > size - payload_offset) {
                return Error(ErrorCode::invalid_argument, "WAV chunk padding exceeds buffer bounds");
            }
            offset = payload_offset + padded_chunk_size;
        }

        if (!have_fmt || !pcm_data) {
            return Error(ErrorCode::invalid_argument, "WAV requires fmt and data chunks");
        }

        if (sample_rate != 16000) {
            return Error(ErrorCode::invalid_argument, "Unsupported sample rate: " + std::to_string(sample_rate) + " Hz (Must be 16000 Hz)");
        }
        if (num_channels != 1) {
            return Error(ErrorCode::invalid_argument, "Unsupported channels: " + std::to_string(num_channels) + " (Must be 1 Mono channel)");
        }
        if (audio_format != 1 || bits_per_sample != 16) {
            return Error(ErrorCode::invalid_argument, "Unsupported encoding: Must be 16-bit PCM integer");
        }
        if (pcm_bytes % sizeof(int16_t) != 0) {
            return Error(ErrorCode::invalid_argument, "WAV PCM data has an incomplete 16-bit sample");
        }
        size_t num_samples = pcm_bytes / sizeof(int16_t);

        std::vector<float> samples(num_samples);
        for (size_t i = 0; i < num_samples; ++i) {
            int16_t val = read_i16_le(pcm_data + i * 2);
            samples[i] = static_cast<float>(val) / 32768.0f;
        }
        return samples;
    }
}

void WhisperEngine::worker_loop() {
    while (worker_running_) {
        std::shared_ptr<RequestItem> item;
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            queue_cv_.wait(lock, [this]() {
                return !request_queue_.empty() || !worker_running_;
            });

            if (!worker_running_ && request_queue_.empty()) {
                break;
            }

            item = request_queue_.front();
            request_queue_.erase(request_queue_.begin());
            if (item->cancelled) {
                item->status = InferenceStatus::Cancelled;
                item->result.status = InferenceStatus::Cancelled;
                item->result.error = Error(ErrorCode::cancelled, "Request cancelled");
                item->cv.notify_all();
                continue;
            }
            item->status = InferenceStatus::Running;
            item->result.status = InferenceStatus::Running;
        }

        auto start_time = std::chrono::high_resolution_clock::now();

        item->result.diagnostics["model_generation"] = static_cast<double>(item->snapshot.model_generation);
        item->result.diagnostics["beam_size"] = static_cast<double>(item->snapshot.beam_size);
        item->result.diagnostics["duration_ms"] = static_cast<double>(item->snapshot.duration_ms);

        // 1. Verify model handle snapshot
        if (!item->snapshot.model_handle || !item->snapshot.model_handle->get_ctx()) {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            item->status = InferenceStatus::Failed;
            item->result.status = InferenceStatus::Failed;
            item->result.error = Error(ErrorCode::not_found, "Model context not available for ASR inference");
            item->cv.notify_all();
            continue;
        }

        struct whisper_context* ctx = item->snapshot.model_handle->get_ctx();

        // 2. Extract PCM audio samples from input tensor
        std::vector<float> pcm_samples;
        if (!item->request.inputs.empty()) {
            const auto& input_t = item->request.inputs[0];
            if (input_t.data_type == DataType::Float32) {
                size_t n_samples = input_t.data.size_bytes() / sizeof(float);
                const float* ptr = reinterpret_cast<const float*>(input_t.data.data());
                pcm_samples.assign(ptr, ptr + n_samples);
            } else if (input_t.data_type == DataType::UInt8 || input_t.data_type == DataType::Int8) {
                // Attempt parsing WAV container
                auto pcm_res = parse_wav_pcm16k_mono(input_t.data.data(), input_t.data.size_bytes());
                if (!pcm_res) {
                    std::lock_guard<std::mutex> lock(queue_mutex_);
                    item->status = InferenceStatus::Failed;
                    item->result.status = InferenceStatus::Failed;
                    item->result.error = pcm_res.error();
                    item->cv.notify_all();
                    continue;
                }
                pcm_samples = std::move(pcm_res.value());
            }
        }

        if (pcm_samples.empty()) {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            item->status = InferenceStatus::Failed;
            item->result.status = InferenceStatus::Failed;
            item->result.error = Error(ErrorCode::invalid_argument, "Empty PCM audio input for ASR");
            item->cv.notify_all();
            continue;
        }

        double source_audio_duration_ms = (static_cast<double>(pcm_samples.size()) / 16000.0) * 1000.0;

        // Apply chunk duration audio windowing if duration_ms > 0
        if (item->snapshot.duration_ms > 0) {
            size_t target_samples = (static_cast<size_t>(item->snapshot.duration_ms) * 16000) / 1000;
            if (pcm_samples.size() > target_samples) {
                pcm_samples.resize(target_samples);
            }
        }

        double effective_decode_duration_ms = (static_cast<double>(pcm_samples.size()) / 16000.0) * 1000.0;
        item->result.diagnostics["source_audio_duration_ms"] = source_audio_duration_ms;
        item->result.diagnostics["effective_decode_duration_ms"] = effective_decode_duration_ms;
        item->result.diagnostics["pcm_samples"] = static_cast<double>(pcm_samples.size());
        item->result.diagnostics["audio_duration_ms"] = effective_decode_duration_ms;
        item->result.diagnostics["audio_windowed"] =
            effective_decode_duration_ms < source_audio_duration_ms ? 1.0 : 0.0;
        // whisper.cpp v1.7.1 pads the mel input by WHISPER_CHUNK_SIZE (30 s) and
        // encodes a fixed audio-context tensor.  duration_ms controls the decode
        // seek range, not the encoder tensor dimensions.
        item->result.diagnostics["encoder_context_ms"] = 30000.0;

        // 3. Configure whisper_full_params from snapshot
        enum whisper_sampling_strategy strat = item->snapshot.emergency_mode || item->snapshot.greedy_strategy ? WHISPER_SAMPLING_GREEDY : WHISPER_SAMPLING_BEAM_SEARCH;
        struct whisper_full_params wparams = whisper_full_default_params(strat);
        wparams.n_threads = 4;
        wparams.duration_ms = item->snapshot.duration_ms; // Propagate configured chunk duration
        wparams.print_special = false;
        wparams.print_progress = false;
        wparams.print_realtime = false;

        // Attach in-flight abort callback for GGML matrix calculation interrupt
        wparams.abort_callback = [](void* user_data) -> bool {
            auto* req_item = static_cast<RequestItem*>(user_data);
            return req_item ? req_item->cancelled.load() : false;
        };
        wparams.abort_callback_user_data = item.get();

        if (strat == WHISPER_SAMPLING_BEAM_SEARCH) {
            wparams.beam_search.beam_size = item->snapshot.beam_size;
        } else {
            wparams.greedy.best_of = 1;
            if (item->snapshot.emergency_mode) {
                wparams.max_tokens = 16;
            }
        }

        // 4. Execute whisper_full neural decoder inference
        int ret = whisper_full(ctx, wparams, pcm_samples.data(), static_cast<int>(pcm_samples.size()));
        if (ret != 0 || item->cancelled.load()) {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            if (item->cancelled.load()) {
                item->status = InferenceStatus::Cancelled;
                item->result.status = InferenceStatus::Cancelled;
                item->result.error = Error(ErrorCode::cancelled, "whisper_full aborted due to emergency/cancellation");
            } else {
                item->status = InferenceStatus::Failed;
                item->result.status = InferenceStatus::Failed;
                item->result.error = Error(ErrorCode::runtime_execution_failure, "whisper_full failed with return code: " + std::to_string(ret));
            }
            item->cv.notify_all();
            continue;
        }

        // 5. Extract decoded transcript text from segments
        std::stringstream ss;
        int n_segments = whisper_full_n_segments(ctx);
        item->result.diagnostics["n_segments"] = static_cast<double>(n_segments);
        for (int i = 0; i < n_segments; ++i) {
            const char* text = whisper_full_get_segment_text(ctx, i);
            if (text) {
                ss << text;
            }
        }
        std::string transcript = ss.str();
        bool has_blank_token = (transcript.find("[BLANK_AUDIO]") != std::string::npos);
        item->result.diagnostics["raw_has_blank_token"] = has_blank_token ? 1.0 : 0.0;
        if (has_blank_token) {
            transcript.clear();
        }
        bool empty_transcript = transcript.empty();

        if (item->request.stream_callback) {
            InferenceResultPartial partial;
            partial.request_id = item->request.request_id;
            partial.step_index = 0;
            partial.text_chunk = transcript;
            partial.is_final = true;
            item->request.stream_callback(partial);
        }

        auto end_time = std::chrono::high_resolution_clock::now();
        double latency_ms = std::chrono::duration<double, std::milli>(end_time - start_time).count();
        double rtf = latency_ms / std::max(1.0, effective_decode_duration_ms);

        auto text_buf = std::make_shared<std::vector<uint8_t>>(transcript.begin(), transcript.end());
        Tensor out_t;
        out_t.name = "transcript_text";
        out_t.shape = {1, static_cast<int64_t>(transcript.size())};
        out_t.data_type = DataType::UInt8;
        out_t.data = std::span<uint8_t>(text_buf->data(), text_buf->size());
        out_t.owning_buffer = text_buf;

        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (item->cancelled.load()) {
            item->status = InferenceStatus::Cancelled;
            item->result.status = InferenceStatus::Cancelled;
            item->result.error = Error(ErrorCode::cancelled, "ASR inference cancelled during execution");
        } else {
            item->status = InferenceStatus::Completed;
            item->result.status = InferenceStatus::Completed;
            item->result.latency_ms = latency_ms;
            item->result.outputs = {out_t};
            item->result.diagnostics["rtf"] = rtf;
            item->result.diagnostics["audio_duration_ms"] = effective_decode_duration_ms;
            item->result.diagnostics["model_generation"] = static_cast<double>(item->snapshot.model_generation);
            item->result.diagnostics["stale_generation"] = (item->snapshot.model_generation < get_model_generation()) ? 1.0 : 0.0;
            item->result.diagnostics["beam_size"] = static_cast<double>(item->snapshot.beam_size);
            item->result.diagnostics["duration_ms"] = static_cast<double>(item->snapshot.duration_ms);
            item->result.diagnostics["empty_transcript"] = empty_transcript ? 1.0 : 0.0;
        }
        item->cv.notify_all();
    }
}

} // namespace backend
} // namespace arise
