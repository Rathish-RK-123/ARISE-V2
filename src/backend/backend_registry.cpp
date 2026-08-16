#include "arise/backend/backend_registry.hpp"

#include <algorithm>
#include <cctype>
#include <mutex>
#include <utility>

namespace arise::backend {
namespace {

std::string normalize(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

Result<ExecutionTarget> parse_target(const std::string& value) {
    const std::string normalized = normalize(value);
    if (normalized == "cpu") return ExecutionTarget::Cpu;
    if (normalized == "gpu") return ExecutionTarget::Gpu;
    if (normalized == "npu") return ExecutionTarget::Npu;
    if (normalized == "accelerator") return ExecutionTarget::Accelerator;
    return Error(ErrorCode::invalid_argument, "unknown execution target: " + value);
}

} // namespace

std::string to_string(ExecutionTarget target) {
    switch (target) {
        case ExecutionTarget::Cpu: return "cpu";
        case ExecutionTarget::Gpu: return "gpu";
        case ExecutionTarget::Npu: return "npu";
        case ExecutionTarget::Accelerator: return "accelerator";
    }
    return "unknown";
}

Result<void> BackendRegistry::register_factory(std::string backend_name, ExecutionTarget target, BackendFactory factory) {
    backend_name = normalize(std::move(backend_name));
    if (backend_name.empty()) return Error(ErrorCode::invalid_argument, "backend name is required");
    if (!factory) return Error(ErrorCode::invalid_argument, "backend factory is required");
    std::unique_lock<std::shared_mutex> lock(mutex_);
    const auto duplicate = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& entry) {
        return entry.backend_name == backend_name && entry.target == target;
    });
    if (duplicate != entries_.end()) {
        return Error(ErrorCode::already_exists, "backend factory already registered: " + backend_name + "@" + to_string(target));
    }
    entries_.push_back({std::move(backend_name), target, std::move(factory)});
    return {};
}

Result<std::shared_ptr<IBackendEngine>> BackendRegistry::create(const BackendSelection& selection) const {
    const std::string name = normalize(selection.backend_name);
    std::shared_lock<std::shared_mutex> lock(mutex_);
    const auto found = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& entry) {
        return entry.backend_name == name && entry.target == selection.target;
    });
    if (found == entries_.end()) {
        return Error(ErrorCode::unavailable, "no verified backend factory registered for " + name + "@" + to_string(selection.target));
    }
    auto created = found->factory();
    if (!created) return created.error();
    if (!created.value()) return Error(ErrorCode::init_failure, "backend factory returned a null engine for " + name);
    return created.value();
}

std::vector<RegisteredBackend> BackendRegistry::registrations() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    std::vector<RegisteredBackend> result;
    result.reserve(entries_.size());
    for (const auto& entry : entries_) result.push_back({entry.backend_name, entry.target});
    return result;
}

Result<BackendSelection> parse_backend_selection(const std::string& selector) {
    if (selector.empty()) return Error(ErrorCode::invalid_argument, "model backend selector is required");
    const size_t separator = selector.find('@');
    if (separator != std::string::npos && selector.find('@', separator + 1) != std::string::npos) {
        return Error(ErrorCode::invalid_argument, "backend selector contains more than one '@': " + selector);
    }
    BackendSelection selection;
    selection.backend_name = normalize(selector.substr(0, separator));
    if (selection.backend_name.empty()) return Error(ErrorCode::invalid_argument, "backend name is required");
    if (separator == std::string::npos) return selection;
    if (separator + 1 == selector.size()) return Error(ErrorCode::invalid_argument, "backend target is required after '@'");
    auto target = parse_target(selector.substr(separator + 1));
    if (!target) return target.error();
    selection.target = target.value();
    return selection;
}

} // namespace arise::backend
