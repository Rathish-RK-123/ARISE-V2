#pragma once
#include "arise/wal/workload_plugin.hpp"

namespace arise {
namespace tests {

inline wal::StateGraph get_mock_cv_graph() {
    wal::StateGraph graph;
    graph.initial_state = "NOMINAL";

    auto make_node = [](const std::string& name, 
                        std::vector<wal::StateTransition> esc, 
                        std::vector<wal::StateTransition> rec) {
        wal::StateNode node;
        node.name = name;
        node.escalations = std::move(esc);
        node.recoveries = std::move(rec);
        return node;
    };

    double t_warn = 70.0, t_action = 74.0, t_crit = 77.0, t_hard = 80.0, t_shutdown = 85.0, t_safe = 65.0;

    auto esc = [](const std::string& target, double thresh) {
        return wal::StateTransition{target, [thresh](const wal::TelemetrySnapshot& t) { 
            auto it = t.find("temp_cpu");
            return it != t.end() && it->second >= thresh; 
        }, nullptr, 0};
    };
    auto rec = [](const std::string& target, double thresh, int dwell) {
        return wal::StateTransition{target, nullptr, [thresh](const wal::TelemetrySnapshot& t) { 
            auto it = t.find("temp_cpu");
            return it != t.end() && it->second < thresh; 
        }, dwell};
    };

    graph.nodes["NOMINAL"] = make_node("NOMINAL", {
        esc("SHUTDOWN", t_shutdown), esc("EMERGENCY", t_hard), esc("RATE_REDUCED", t_crit),
        esc("LIGHT_MODEL", t_action), esc("MODEL_ADAPTED", t_warn)
    }, {});
    graph.nodes["MODEL_ADAPTED"] = make_node("MODEL_ADAPTED", {
        esc("SHUTDOWN", t_shutdown), esc("EMERGENCY", t_hard), esc("RATE_REDUCED", t_crit),
        esc("LIGHT_MODEL", t_action)
    }, { rec("NOMINAL", t_safe, 10) });
    graph.nodes["LIGHT_MODEL"] = make_node("LIGHT_MODEL", {
        esc("SHUTDOWN", t_shutdown), esc("EMERGENCY", t_hard), esc("RATE_REDUCED", t_crit)
    }, { rec("MODEL_ADAPTED", t_warn, 10) });
    graph.nodes["RATE_REDUCED"] = make_node("RATE_REDUCED", {
        esc("SHUTDOWN", t_shutdown), esc("EMERGENCY", t_hard)
    }, { rec("LIGHT_MODEL", t_action, 20) });
    graph.nodes["EMERGENCY"] = make_node("EMERGENCY", {
        esc("SHUTDOWN", t_shutdown)
    }, { rec("RATE_REDUCED", t_crit, 45) });
    graph.nodes["SHUTDOWN"] = make_node("SHUTDOWN", {}, {});

    return graph;
}

} // namespace tests
} // namespace arise
