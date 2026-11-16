#include "arise/wal/plugin_abi.h"
#include "arise/backend/backend_interface.hpp"
#include "arise/backend/onnx_engine.hpp"
#include <span>
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <memory>
#include <optional>
#include <poll.h>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <string>
#include <vector>
#include <iostream>

namespace {

constexpr int kCAbiFloat32 = 0;
constexpr uint32_t kCaptureWidth = 640;
constexpr uint32_t kCaptureHeight = 480;
constexpr size_t kCaptureBufferCount = 3;

struct MappedBuffer {
    void* address{nullptr};
    size_t length{0};
};

int retry_ioctl(const int fd, const unsigned long request, void* argument) {
    int result = 0;
    do {
        result = ::ioctl(fd, request, argument);
    } while (result == -1 && errno == EINTR);
    return result;
}

class V4L2Capture final {
public:
    ~V4L2Capture() { close(); }

    bool open(const std::string& device_path) {
        close();
        fd_ = ::open(device_path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd_ < 0) return false;

        v4l2_capability capabilities{};
        if (retry_ioctl(fd_, VIDIOC_QUERYCAP, &capabilities) == -1 ||
            !(capabilities.capabilities & V4L2_CAP_VIDEO_CAPTURE) ||
            !(capabilities.capabilities & V4L2_CAP_STREAMING)) {
            close();
            return false;
        }

        v4l2_format format{};
        format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        format.fmt.pix.width = kCaptureWidth;
        format.fmt.pix.height = kCaptureHeight;
        format.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
        format.fmt.pix.field = V4L2_FIELD_NONE;
        if (retry_ioctl(fd_, VIDIOC_S_FMT, &format) == -1 ||
            format.fmt.pix.pixelformat != V4L2_PIX_FMT_YUYV || format.fmt.pix.width == 0 ||
            format.fmt.pix.height == 0 || format.fmt.pix.width % 2 != 0) {
            close();
            return false;
        }
        width_ = format.fmt.pix.width;
        height_ = format.fmt.pix.height;

        v4l2_requestbuffers request{};
        request.count = kCaptureBufferCount;
        request.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        request.memory = V4L2_MEMORY_MMAP;
        if (retry_ioctl(fd_, VIDIOC_REQBUFS, &request) == -1 || request.count < 2) {
            close();
            return false;
        }

        buffers_.resize(request.count);
        for (uint32_t index = 0; index < request.count; ++index) {
            v4l2_buffer buffer{};
            buffer.type = request.type;
            buffer.memory = request.memory;
            buffer.index = index;
            if (retry_ioctl(fd_, VIDIOC_QUERYBUF, &buffer) == -1) {
                close();
                return false;
            }
            buffers_[index].length = buffer.length;
            buffers_[index].address = ::mmap(nullptr, buffer.length, PROT_READ | PROT_WRITE,
                                              MAP_SHARED, fd_, static_cast<off_t>(buffer.m.offset));
            if (buffers_[index].address == MAP_FAILED) {
                buffers_[index].address = nullptr;
                close();
                return false;
            }
            if (retry_ioctl(fd_, VIDIOC_QBUF, &buffer) == -1) {
                close();
                return false;
            }
        }

        v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (retry_ioctl(fd_, VIDIOC_STREAMON, &type) == -1) {
            close();
            return false;
        }
        streaming_ = true;
        return true;
    }

    bool capture_nchw(const uint32_t output_size, std::vector<float>* output) {
        if (fd_ < 0 || !streaming_ || output == nullptr || output_size == 0) return false;
        pollfd descriptor{fd_, POLLIN, 0};
        int ready = 0;
        do {
            ready = ::poll(&descriptor, 1, 2000);
        } while (ready < 0 && errno == EINTR);
        if (ready <= 0 || (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL))) return false;

        v4l2_buffer buffer{};
        buffer.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buffer.memory = V4L2_MEMORY_MMAP;
        if (retry_ioctl(fd_, VIDIOC_DQBUF, &buffer) == -1 || buffer.index >= buffers_.size()) return false;

        const auto requeue = [this, &buffer]() { return retry_ioctl(fd_, VIDIOC_QBUF, &buffer) != -1; };
        if (buffer.bytesused < width_ * height_ * 2U) {
            requeue();
            return false;
        }
        const auto* yuyv = static_cast<const uint8_t*>(buffers_[buffer.index].address);
        output->assign(static_cast<size_t>(3) * output_size * output_size, 0.0F);
        const size_t plane = static_cast<size_t>(output_size) * output_size;
        for (uint32_t y = 0; y < output_size; ++y) {
            const uint32_t source_y = std::min(height_ - 1, static_cast<uint32_t>((static_cast<uint64_t>(y) * height_) / output_size));
            for (uint32_t x = 0; x < output_size; ++x) {
                const uint32_t source_x = std::min(width_ - 1, static_cast<uint32_t>((static_cast<uint64_t>(x) * width_) / output_size));
                const size_t offset = (static_cast<size_t>(source_y) * width_ + (source_x & ~1U)) * 2U;
                const float y_value = static_cast<float>(yuyv[offset]);
                const float u_value = static_cast<float>(yuyv[offset + 1]) - 128.0F;
                const float v_value = static_cast<float>(yuyv[offset + 3]) - 128.0F;
                const auto normalize = [](const float value) { return std::clamp(value, 0.0F, 255.0F) / 255.0F; };
                const size_t destination = static_cast<size_t>(y) * output_size + x;
                (*output)[destination] = normalize(y_value + 1.402F * v_value);
                (*output)[plane + destination] = normalize(y_value - 0.344136F * u_value - 0.714136F * v_value);
                (*output)[2 * plane + destination] = normalize(y_value + 1.772F * u_value);
            }
        }
        return requeue();
    }

private:
    void close() {
        if (fd_ >= 0 && streaming_) {
            v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            retry_ioctl(fd_, VIDIOC_STREAMOFF, &type);
        }
        streaming_ = false;
        for (auto& buffer : buffers_) {
            if (buffer.address != nullptr) ::munmap(buffer.address, buffer.length);
        }
        buffers_.clear();
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
    }

    int fd_{-1};
    uint32_t width_{0};
    uint32_t height_{0};
    bool streaming_{false};
    std::vector<MappedBuffer> buffers_;
};

std::optional<std::string> json_string_field(const char* json, const std::string_view field) {
    if (json == nullptr) return std::nullopt;
    const std::string value(json);
    const std::string key = "\"" + std::string(field) + "\"";
    const auto key_position = value.find(key);
    if (key_position == std::string::npos) return std::nullopt;
    const auto colon = value.find(':', key_position + key.size());
    if (colon == std::string::npos) return std::nullopt;
    const auto first_quote = value.find('"', colon + 1);
    if (first_quote == std::string::npos) return std::nullopt;
    const auto second_quote = value.find('"', first_quote + 1);
    if (second_quote == std::string::npos) return std::nullopt;
    return value.substr(first_quote + 1, second_quote - first_quote - 1);
}

std::optional<uint32_t> model_input_size(const char* model_id) {
    if (model_id == nullptr) return std::nullopt;
    const std::string_view id(model_id);
    if (id == "heavy") return 640;
    if (id == "medium") return 480;
    if (id == "light") return 320;
    return std::nullopt;
}

} // namespace

static ARISEPluginManifest g_manifest = {
    "ComputerVision Reference Plugin",
    "409f58ca-52c6-43b9-a292-628d052a5105",
    "1.0.0",
    ARISE_PLUGIN_ABI_VERSION,
    ARISE_PLUGIN_API_VERSION,
    "ComputerVision",
    "ONNX",
    "Metrics,StateGraph,Backend,Calibration,WorkloadInput,V4L2",
    "6.0",
    "ARISE Team"
};

struct ARISEPluginHandle {
    bool initialized = false;
    std::string device_path{"/dev/video0"};
    std::unique_ptr<V4L2Capture> capture;
};

#ifdef __cplusplus
extern "C" {
#endif

const ARISEPluginManifest* arise_plugin_manifest(void) {
    return &g_manifest;
}

ARISEPluginHandle* arise_plugin_create(void) {
    return new ARISEPluginHandle();
}

void arise_plugin_destroy(ARISEPluginHandle* plugin) {
    delete plugin;
}

int arise_plugin_initialize(ARISEPluginHandle* plugin) {
    if (plugin) plugin->initialized = true;
    return 0;
}

int arise_plugin_configure(ARISEPluginHandle* plugin, const char* config_json) {
    if (plugin == nullptr) return -1;
    if (const auto configured_path = json_string_field(config_json, "device_path"); configured_path && !configured_path->empty()) {
        plugin->device_path = *configured_path;
    } else if (const char* environment_path = std::getenv("ARISE_CV_DEVICE"); environment_path != nullptr && *environment_path != '\0') {
        plugin->device_path = environment_path;
    }

    // Configure is part of ARMED lifecycle setup. It must be passive: storing
    // a device path is permitted, but opening /dev/video* is reserved for the
    // explicit ACTIVE transition in arise_plugin_start().
    return 0;
}

int arise_plugin_acquire(ARISEPluginHandle* plugin) {
    if (plugin == nullptr) return -1;
    if (plugin->capture != nullptr) return 0;
    auto capture = std::make_unique<V4L2Capture>();
    if (!capture->open(plugin->device_path)) return -1;
    plugin->capture = std::move(capture);
    return 0;
}
int arise_plugin_start(ARISEPluginHandle* plugin) {
    // Keep direct C-ABI callers compatible while the generic runtime calls
    // acquire() explicitly before start().
    return arise_plugin_acquire(plugin);
}
int arise_plugin_pause(ARISEPluginHandle* plugin) { return 0; }
int arise_plugin_resume(ARISEPluginHandle* plugin) { return 0; }
int arise_plugin_release(ARISEPluginHandle* plugin) {
    if (plugin == nullptr) return -1;
    plugin->capture.reset();
    return 0;
}
int arise_plugin_stop(ARISEPluginHandle* plugin) { return arise_plugin_release(plugin); }
int arise_plugin_shutdown(ARISEPluginHandle* plugin) {
    return arise_plugin_release(plugin);
}

size_t arise_plugin_get_metrics(ARISEPluginHandle* plugin, CMetricDef** out_metrics) {
    *out_metrics = new CMetricDef[2];
    (*out_metrics)[0] = {"fps", 0, "frames/sec"};
    (*out_metrics)[1] = {"mAP50", 1, "score"};
    return 2;
}

void arise_plugin_free_metrics(CMetricDef* metrics) {
    delete[] metrics;
}

CStateGraph* arise_plugin_get_graph(ARISEPluginHandle* plugin) {
    CStateGraph* graph = new CStateGraph();
    graph->initial_state = "NOMINAL";
    graph->num_nodes = 6;
    graph->nodes = new CStateNode[6];

    auto make_node = [](CStateNode& n, const char* name, int num_esc, int num_rec) {
        n.name = name;
        n.num_escalations = num_esc;
        n.escalations = num_esc ? new CStateTransition[num_esc] : nullptr;
        n.num_recoveries = num_rec;
        n.recoveries = num_rec ? new CStateTransition[num_rec] : nullptr;
    };

    make_node(graph->nodes[0], "NOMINAL", 5, 0);
    graph->nodes[0].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[0].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[0].escalations[2] = {"RATE_REDUCED", 0};
    graph->nodes[0].escalations[3] = {"LIGHT_MODEL", 0};
    graph->nodes[0].escalations[4] = {"MODEL_ADAPTED", 0};

    make_node(graph->nodes[1], "MODEL_ADAPTED", 4, 1);
    graph->nodes[1].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[1].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[1].escalations[2] = {"RATE_REDUCED", 0};
    graph->nodes[1].escalations[3] = {"LIGHT_MODEL", 0};
    graph->nodes[1].recoveries[0] = {"NOMINAL", 10};

    make_node(graph->nodes[2], "LIGHT_MODEL", 3, 1);
    graph->nodes[2].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[2].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[2].escalations[2] = {"RATE_REDUCED", 0};
    graph->nodes[2].recoveries[0] = {"MODEL_ADAPTED", 10};

    make_node(graph->nodes[3], "RATE_REDUCED", 2, 1);
    graph->nodes[3].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[3].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[3].recoveries[0] = {"LIGHT_MODEL", 20};

    make_node(graph->nodes[4], "EMERGENCY", 1, 1);
    graph->nodes[4].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[4].recoveries[0] = {"RATE_REDUCED", 45};

    make_node(graph->nodes[5], "SHUTDOWN", 0, 0);

    return graph;
}

void arise_plugin_free_graph(CStateGraph* graph) {
    if (!graph) return;
    for (size_t i = 0; i < graph->num_nodes; ++i) {
        delete[] graph->nodes[i].escalations;
        delete[] graph->nodes[i].recoveries;
    }
    delete[] graph->nodes;
    delete graph;
}

bool arise_plugin_eval_escalation(ARISEPluginHandle* plugin, const char* state_c, const char* target_c, const CTelemetryMetric* metrics, size_t num_metrics) {
    std::string target(target_c);
    double t = 0.0;
    bool found_t = false;
    for (size_t i = 0; i < num_metrics; ++i) {
        if (std::string(metrics[i].key) == "temp_cpu") {
            t = metrics[i].value;
            found_t = true;
            break;
        }
    }
    if (!found_t) return false;

    if (target == "SHUTDOWN") return t >= 85.0;
    if (target == "EMERGENCY") return t >= 80.0;
    if (target == "RATE_REDUCED") return t >= 77.0;
    if (target == "LIGHT_MODEL") return t >= 74.0;
    if (target == "MODEL_ADAPTED") return t >= 70.0;
    return false;
}

bool arise_plugin_eval_recovery(ARISEPluginHandle* plugin, const char* state_c, const char* target_c, const CTelemetryMetric* metrics, size_t num_metrics) {
    std::string state(state_c);
    std::string target(target_c);
    double t = 0.0;
    bool found_t = false;
    for (size_t i = 0; i < num_metrics; ++i) {
        if (std::string(metrics[i].key) == "temp_cpu") {
            t = metrics[i].value;
            found_t = true;
            break;
        }
    }
    if (!found_t) return false;

    if (state == "MODEL_ADAPTED" && target == "NOMINAL") return t < 65.0;
    if (state == "LIGHT_MODEL" && target == "MODEL_ADAPTED") return t < 70.0;
    if (state == "RATE_REDUCED" && target == "LIGHT_MODEL") return t < 74.0;
    if (state == "EMERGENCY" && target == "RATE_REDUCED") return t < 77.0;
    return false;
}

CResourceProfile* arise_plugin_get_resources(ARISEPluginHandle* plugin) {
    CResourceProfile* p = new CResourceProfile();
    p->expected_memory_bytes = 150 * 1024 * 1024;
    p->expected_storage_bytes = 50 * 1024 * 1024;
    p->num_compute_units = 1;
    p->compute_units = new const char*[1];
    p->compute_units[0] = "CPU";
    return p;
}

void arise_plugin_free_resources(CResourceProfile* profile) {
    if (profile) {
        delete[] profile->compute_units;
        delete profile;
    }
}

void arise_plugin_run_calibration(ARISEPluginHandle* plugin) {}
void arise_plugin_execute_action(ARISEPluginHandle* plugin, const char* action_name, const CActionPayload* payload) {
    if (!plugin || !action_name || !payload) return;
    
    std::cout << "[CV_PLUGIN] Action received: " << action_name << "\n";
    std::cout << "[CV_PLUGIN] Type: " << payload->type << "\n";
    
    if (payload->type == ARISE_ACTION_MODEL_SWITCH) {
        if (payload->data.model_switch.model_id) {
            std::string m(payload->data.model_switch.model_id, payload->data.model_switch.model_id_len);
            std::cout << "[CV_PLUGIN] ModelID: " << m << "\n";
        }
    } else if (payload->type == ARISE_ACTION_RATE_CHANGE) {
        std::cout << "[CV_PLUGIN] Rate: " << payload->data.rate_change.target_rate << "\n";
    } else if (payload->type == ARISE_ACTION_QUALITY_SCALE) {
        std::cout << "[CV_PLUGIN] Scale: " << payload->data.quality_scale.scale << "\n";
    } else if (payload->type == ARISE_ACTION_GENERIC_KV) {
        if (payload->data.generic_kv.key && payload->data.generic_kv.value) {
            std::string k(payload->data.generic_kv.key, payload->data.generic_kv.key_len);
            std::string v(payload->data.generic_kv.value, payload->data.generic_kv.value_len);
            std::cout << "[CV_PLUGIN] Key: " << k << " Val: " << v << "\n";
        }
    }
    std::cout.flush();
}

size_t arise_plugin_get_telemetry_keys(ARISEPluginHandle* plugin, const char*** out_keys) {
    *out_keys = new const char*[2];
    (*out_keys)[0] = "temp_cpu";
    (*out_keys)[1] = "power_total";
    return 2;
}

void arise_plugin_free_telemetry_keys(const char** keys) { delete[] keys; }

size_t arise_plugin_get_default_qos_hints(ARISEPluginHandle* plugin, CQoSHint** out_hints) {
    *out_hints = new CQoSHint[1];
    (*out_hints)[0] = {"target_fps", "30"};
    return 1;
}

void arise_plugin_free_qos_hints(CQoSHint* hints) { delete[] hints; }

// Backend implementation
ARISEBackendHandle* arise_plugin_create_backend(ARISEPluginHandle* /*plugin*/, const char* backend_name) {
    if (std::string(backend_name) == "ONNX" || std::string(backend_name) == "onnx" || std::string(backend_name).empty()) {
        return reinterpret_cast<ARISEBackendHandle*>(new arise::backend::ONNXEngine());
    }
    return nullptr;
}

void arise_plugin_destroy_backend(ARISEBackendHandle* backend) {
    auto* eng = reinterpret_cast<arise::backend::ONNXEngine*>(backend);
    delete eng;
}

ARISEModelHandle* arise_plugin_backend_load_model(ARISEBackendHandle* backend, const char* model_id, const char* model_path) {
    auto* eng = reinterpret_cast<arise::backend::ONNXEngine*>(backend);
    auto res = eng->load_model(model_id, model_path);
    if (!res) return nullptr;
    return reinterpret_cast<ARISEModelHandle*>(res.value().release());
}

void arise_plugin_backend_unload_model(ARISEBackendHandle* /*backend*/, ARISEModelHandle* model) {
    auto* mh = reinterpret_cast<arise::backend::IModelHandle*>(model);
    delete mh;
}

int arise_plugin_backend_infer(ARISEBackendHandle* backend, ARISEModelHandle* model, 
                               const CTensor* inputs, size_t num_inputs,
                               CTensor* outputs, size_t num_outputs) {
    auto* eng = reinterpret_cast<arise::backend::ONNXEngine*>(backend);
    auto* mh = reinterpret_cast<arise::backend::IModelHandle*>(model);

    std::vector<arise::backend::Tensor> cpp_inputs;
    for (size_t i = 0; i < num_inputs; ++i) {
        std::vector<int64_t> shape(inputs[i].shape, inputs[i].shape + inputs[i].num_dims);
        cpp_inputs.push_back({inputs[i].name, shape, static_cast<arise::backend::DataType>(inputs[i].data_type), 
                              std::span<uint8_t>(reinterpret_cast<uint8_t*>(inputs[i].data), inputs[i].data_size)});
    }

    std::vector<arise::backend::Tensor> cpp_outputs;
    for (size_t i = 0; i < num_outputs; ++i) {
        std::vector<int64_t> shape(outputs[i].shape, outputs[i].shape + outputs[i].num_dims);
        cpp_outputs.push_back({outputs[i].name, shape, static_cast<arise::backend::DataType>(outputs[i].data_type), 
                               std::span<uint8_t>(reinterpret_cast<uint8_t*>(outputs[i].data), outputs[i].data_size)});
    }

    auto res = eng->infer(mh, cpp_inputs, cpp_outputs);
    return res ? 0 : 1;
}

size_t arise_plugin_backend_get_output_count(ARISEBackendHandle*, ARISEModelHandle* model) {
    const auto* handle = reinterpret_cast<const arise::backend::ONNXModelHandle*>(model);
    return handle == nullptr ? 0U : handle->get_output_names().size();
}

int arise_plugin_create_workload_inputs(ARISEPluginHandle* plugin, const char* model_id,
                                        CWorkloadInputs* out_inputs) {
    if (plugin == nullptr || plugin->capture == nullptr || out_inputs == nullptr) return -1;
    *out_inputs = {};
    const auto size = model_input_size(model_id);
    if (!size) return -1;

    std::vector<float> frame;
    if (!plugin->capture->capture_nchw(*size, &frame)) return -1;

    auto* tensors = static_cast<CTensor*>(std::calloc(1, sizeof(CTensor)));
    auto* shape = static_cast<int64_t*>(std::malloc(4 * sizeof(int64_t)));
    auto* data = std::malloc(frame.size() * sizeof(float));
    if (tensors == nullptr || shape == nullptr || data == nullptr) {
        std::free(tensors);
        std::free(shape);
        std::free(data);
        return -1;
    }
    shape[0] = 1;
    shape[1] = 3;
    shape[2] = *size;
    shape[3] = *size;
    std::memcpy(data, frame.data(), frame.size() * sizeof(float));
    tensors[0] = {"images", shape, 4, kCAbiFloat32, data, frame.size() * sizeof(float)};
    out_inputs->tensors = tensors;
    out_inputs->num_tensors = 1;
    return 0;
}

void arise_plugin_free_workload_inputs(CWorkloadInputs* inputs) {
    if (inputs == nullptr) return;
    for (size_t index = 0; index < inputs->num_tensors; ++index) {
        std::free(const_cast<int64_t*>(inputs->tensors[index].shape));
        std::free(inputs->tensors[index].data);
    }
    std::free(inputs->tensors);
    *inputs = {};
}

#ifdef __cplusplus
}
#endif
