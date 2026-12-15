#include <chrono>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "graph/DependencyGraph.h"

namespace {

using Clock = std::chrono::steady_clock;

int ReadEnvInt(const char* name, int default_value) {
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') {
        return default_value;
    }

    try {
        return std::max(1, std::stoi(value));
    } catch (...) {
        return default_value;
    }
}

std::unordered_map<std::string, BazelTarget> BuildSyntheticTargets(
    int node_count,
    int fanout,
    int cycle_span) {
    std::unordered_map<std::string, BazelTarget> targets;
    targets.reserve(static_cast<size_t>(node_count));

    for (int index = 0; index < node_count; ++index) {
        BazelTarget target;
        target.name = "lib" + std::to_string(index);
        target.path = "//bench";
        target.full_label = "//bench:" + target.name;
        target.rule_type = "cc_library";
        target.deps.reserve(static_cast<size_t>(fanout + 2));

        for (int edge = 1; edge <= fanout; ++edge) {
            const int dependency_index = (index + edge) % node_count;
            target.deps.push_back("//bench:lib" + std::to_string(dependency_index));
        }

        if (cycle_span > 1 && index % cycle_span == 0) {
            const int back_edge = (index - cycle_span + node_count) % node_count;
            target.deps.push_back("//bench:lib" + std::to_string(back_edge));
        }

        targets.emplace(target.full_label, std::move(target));
    }

    return targets;
}

template <typename Fn>
double MeasureAverageMs(int rounds, Fn&& fn) {
    const auto start = Clock::now();
    for (int round = 0; round < rounds; ++round) {
        fn();
    }
    const auto end = Clock::now();
    const auto total_ms = std::chrono::duration<double, std::milli>(end - start).count();
    return total_ms / static_cast<double>(rounds);
}

void PrintMetric(const std::string& label, double value_ms) {
    std::cout << std::left << std::setw(24) << label
              << " : " << std::fixed << std::setprecision(3)
              << value_ms << " ms\n";
}

}  // namespace

int main() {
    const int node_count = ReadEnvInt("NODES", 3000);
    const int fanout = ReadEnvInt("FANOUT", 6);
    const int cycle_span = ReadEnvInt("CYCLE_SPAN", 9);
    const int build_rounds = ReadEnvInt("BUILD_ROUNDS", 5);
    const int query_rounds = ReadEnvInt("QUERY_ROUNDS", 20);
    const int reachability_stride = ReadEnvInt("REACHABILITY_STRIDE", 11);

    std::cout << "Graph micro-benchmark\n";
    std::cout << "nodes=" << node_count
              << " fanout=" << fanout
              << " cycle_span=" << cycle_span
              << " build_rounds=" << build_rounds
              << " query_rounds=" << query_rounds << "\n\n";

    const auto targets = BuildSyntheticTargets(node_count, fanout, cycle_span);

    const double build_graph_ms = MeasureAverageMs(build_rounds, [&]() {
        DependencyGraph graph(targets);
        (void)graph;
    });

    DependencyGraph graph(targets);

    const double cycle_scan_ms = MeasureAverageMs(query_rounds, [&]() {
        auto cycles = graph.FindCycles();
        volatile size_t cycle_count = cycles.size();
        (void)cycle_count;
    });

    const double unused_scan_ms = MeasureAverageMs(query_rounds, [&]() {
        auto unused = graph.FindAllUnusedDependencies();
        volatile size_t unused_count = unused.size();
        (void)unused_count;
    });

    const double reachability_ms = MeasureAverageMs(query_rounds, [&]() {
        size_t reachable_count = 0;
        for (int index = 0; index < node_count; index += std::max(1, reachability_stride)) {
            const int target_index = (index + fanout + cycle_span) % node_count;
            if (graph.HasTransitiveDependency(
                    "//bench:lib" + std::to_string(index),
                    "//bench:lib" + std::to_string(target_index))) {
                ++reachable_count;
            }
        }
        volatile size_t sink = reachable_count;
        (void)sink;
    });

    PrintMetric("Build graph", build_graph_ms);
    PrintMetric("Find cycles", cycle_scan_ms);
    PrintMetric("Unused scan", unused_scan_ms);
    PrintMetric("Reachability batch", reachability_ms);

    return 0;
}
