#pragma once

#include "arise/backend/backend_interface.hpp"

#include <functional>
#include <memory>
#include <shared_mutex>
#include <string>
#include <vector>

namespace arise::backend {

// A selection target is declarative.  Registration only means ARISE has a
// factory for the exact backend/target pair; it never implies a device was
// discovered or verified on this host.
enum class ExecutionTarget { Cpu, Gpu, Npu, Accelerator };

[[nodiscard]] std::string to_string(ExecutionTarget target);

struct BackendSelection {
    std::string backend_name;
    ExecutionTarget target{ExecutionTarget::Cpu};
};

struct RegisteredBackend {
    std::string backend_name;
    ExecutionTarget target{ExecutionTarget::Cpu};
};

using BackendFactory = std::function<Result<std::shared_ptr<IBackendEngine>>()>;

// Thread-safe registry used by Runtime.  Backends register themselves by name
// and target; the runtime has no workload/domain-specific backend switch.
class BackendRegistry final {
public:
    Result<void> register_factory(std::string backend_name, ExecutionTarget target, BackendFactory factory);
    Result<std::shared_ptr<IBackendEngine>> create(const BackendSelection& selection) const;
    [[nodiscard]] std::vector<RegisteredBackend> registrations() const;

private:
    struct Entry {
        std::string backend_name;
        ExecutionTarget target{ExecutionTarget::Cpu};
        BackendFactory factory;
    };

    mutable std::shared_mutex mutex_;
    std::vector<Entry> entries_;
};

// Contract model backends use "backend" or "backend@cpu|gpu|npu|accelerator".
// An omitted target is CPU, the only built-in, verified execution target.
Result<BackendSelection> parse_backend_selection(const std::string& selector);

} // namespace arise::backend
