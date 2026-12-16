#include "DependencyGraph.h"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <sstream>
#include <vector>
#include <future>
#include <mutex>
#include <numeric>
#include <cmath>
#include <cassert>

// ============================================================================
// Construction
// ============================================================================

DependencyGraph::DependencyGraph(const std::unordered_map<std::string, BazelTarget>& targets)
    : source_analyzer_(nullptr),
      owned_targets_(),                       // empty – we only hold a reference
      graph_targets_(targets) {
    BuildGraph();
    BuildReverseDependencies();
}

// Private constructor used by deserialization – skips BuildGraph / BuildReverseDependencies
// because the graph structures are populated directly from the serialized data.
DependencyGraph::DependencyGraph(
    const std::unordered_map<std::string, BazelTarget>& /*targets_placeholder*/,
    bool /*skip_build*/)
    : source_analyzer_(nullptr),
      owned_targets_(),
      graph_targets_(owned_targets_) {
    // Intentionally empty – graph_ / adjacency_set_ / etc. must be filled
    // after construction (e.g. by DeserializeFromJson).
}

// ============================================================================
// SourceAnalyzer setter
// ============================================================================

void DependencyGraph::SetSourceAnalyzer(SourceAnalyzer* source_analyzer) const {
    // source_analyzer_ is read by analysis methods that run after construction.
    // Protect with exclusive lock since it is a write.
    std::unique_lock<std::shared_mutex> lock(cache_mutex_);
    source_analyzer_ = source_analyzer;
}

// ============================================================================
// BuildGraph – also takes care of reserve() for hot-path vectors (opt 4)
// ============================================================================

void DependencyGraph::BuildGraph() {
    graph_.clear();
    adjacency_set_.clear();
    node_names_.clear();
    node_ids_.clear();
    adjacency_ids_.clear();

    graph_.reserve(graph_targets_.size());
    adjacency_set_.reserve(graph_targets_.size());
    node_names_.reserve(graph_targets_.size());
    node_ids_.reserve(graph_targets_.size());
    adjacency_ids_.reserve(graph_targets_.size());

    for (const auto& [name, target] : graph_targets_) {
        const size_t from_id = GetOrCreateNodeId(name);

        // Pre-reserve adjacency list for this node
        adjacency_ids_[from_id].reserve(target.deps.size());

        std::vector<std::string> dependencies;
        std::unordered_set<std::string> dependency_set;
        dependencies.reserve(target.deps.size());
        dependency_set.reserve(target.deps.size());

        for (const auto& dep : target.deps) {
            std::string simplified_dep = SimplifyDependencyName(dep);
            if (!simplified_dep.empty() && simplified_dep.find("@") == std::string::npos) {
                const auto [_, inserted] = dependency_set.insert(simplified_dep);
                if (!inserted) {
                    continue;
                }
                const size_t to_id = GetOrCreateNodeId(simplified_dep);
                adjacency_ids_[from_id].push_back(to_id);
                dependencies.push_back(std::move(simplified_dep));
            }
        }

        // Shrink adjacency if over-reserved
        if (adjacency_ids_[from_id].capacity() > adjacency_ids_[from_id].size() * 2) {
            adjacency_ids_[from_id].shrink_to_fit();
        }

        graph_[name] = std::move(dependencies);
        adjacency_set_[name] = std::move(dependency_set);
    }
}

void DependencyGraph::BuildReverseDependencies() {
    reverse_deps_cache_.clear();
    reverse_deps_cache_.reserve(graph_.size());

    for (const auto& [target, deps] : graph_) {
        for (const auto& dep : deps) {
            reverse_deps_cache_[dep].insert(target);
        }
    }
}

// ============================================================================
// Helpers
// ============================================================================

std::string DependencyGraph::SimplifyDependencyName(const std::string& dep) const {
    const size_t first_space = dep.find_first_of(" \t\n");
    if (first_space == std::string::npos) {
        return dep;
    }

    std::string result;
    result.reserve(dep.size());
    for (char ch : dep) {
        if (ch != ' ' && ch != '\t' && ch != '\n') {
            result.push_back(ch);
        }
    }
    return result;
}

size_t DependencyGraph::GetOrCreateNodeId(const std::string& node_name) {
    const auto it = node_ids_.find(node_name);
    if (it != node_ids_.end()) {
        return it->second;
    }

    const size_t new_id = node_names_.size();
    node_names_.push_back(node_name);
    node_ids_.emplace(node_name, new_id);
    adjacency_ids_.emplace_back();
    return new_id;
}

size_t DependencyGraph::GetNodeId(const std::string& node_name) const {
    const auto it = node_ids_.find(node_name);
    return it == node_ids_.end() ? static_cast<size_t>(-1) : it->second;
}

// ============================================================================
// Cycle detection (unchanged logic)
// ============================================================================

std::vector<std::vector<std::string>> DependencyGraph::FindCycles() const {
    std::vector<std::vector<std::string>> cycles;
    std::unordered_map<std::string, int> color;
    std::unordered_map<std::string, std::string> parent;
    std::set<std::string> cycle_signatures;
    color.reserve(graph_.size());
    parent.reserve(graph_.size());

    const auto components = FindStronglyConnectedComponents();
    for (const auto& component : components) {
        if (component.empty()) {
            continue;
        }

        if (component.size() == 1) {
            const auto only_node_it = component.begin();
            auto graph_it = graph_.find(*only_node_it);
            if (graph_it == graph_.end() ||
                std::find(graph_it->second.begin(), graph_it->second.end(), *only_node_it) ==
                    graph_it->second.end()) {
                continue;
            }
            std::vector<std::string> self_cycle = {*only_node_it};
            const std::string signature = CanonicalizeCycle(self_cycle);
            if (cycle_signatures.insert(signature).second) {
                cycles.push_back(std::move(self_cycle));
            }
            continue;
        }

        if (component.size() == 2) {
            auto it = component.begin();
            const std::string first = *it;
            ++it;
            const std::string second = *it;
            if (HasDirectEdge(first, second) && HasDirectEdge(second, first)) {
                std::vector<std::string> cycle = {first, second};
                const std::string signature = CanonicalizeCycle(cycle);
                if (cycle_signatures.insert(signature).second) {
                    cycles.push_back(std::move(cycle));
                }
            }
            // A member of the 2-node SCC may also have a self-loop; report it
            // in addition to the mutual-pair cycle above.
            for (const auto& member : component) {
                if (HasDirectEdge(member, member)) {
                    std::vector<std::string> self_cycle = {member};
                    const std::string signature = CanonicalizeCycle(self_cycle);
                    if (cycle_signatures.insert(signature).second) {
                        cycles.push_back(std::move(self_cycle));
                    }
                }
            }
            continue;
        }

        for (const auto& node : component) {
            if (color[node] == 0) {
                FindCyclesDFS(node, color, parent, cycles, cycle_signatures, &component);
            }
        }
    }

    return cycles;
}

void DependencyGraph::FindCyclesDFS(
    const std::string& node,
    std::unordered_map<std::string, int>& color,
    std::unordered_map<std::string, std::string>& parent,
    std::vector<std::vector<std::string>>& cycles,
    std::set<std::string>& cycle_signatures,
    const std::unordered_set<std::string>* allowed_nodes) const {

    color[node] = 1;

    auto it = graph_.find(node);
    if (it != graph_.end()) {
        for (const auto& neighbor : it->second) {
            if (allowed_nodes && allowed_nodes->find(neighbor) == allowed_nodes->end()) {
                continue;
            }
            if (color[neighbor] == 0) {
                parent[neighbor] = node;
                FindCyclesDFS(neighbor, color, parent, cycles, cycle_signatures, allowed_nodes);
            } else if (color[neighbor] == 1) {
                if (neighbor == node) {
                    // Self-loop: emit a 1-node cycle. The back-trace below
                    // would otherwise produce an empty path and skip it.
                    std::vector<std::string> self_cycle = {node};
                    const std::string signature = CanonicalizeCycle(self_cycle);
                    if (cycle_signatures.insert(signature).second) {
                        cycles.push_back(std::move(self_cycle));
                    }
                    continue;
                }
                std::vector<std::string> cycle;
                std::string current = node;

                while (current != neighbor) {
                    cycle.push_back(current);
                    const auto parent_it = parent.find(current);
                    if (parent_it == parent.end()) {
                        cycle.clear();
                        break;
                    }
                    current = parent_it->second;
                }
                if (cycle.empty()) {
                    continue;
                }
                cycle.push_back(neighbor);

                std::reverse(cycle.begin(), cycle.end());
                const std::string signature = CanonicalizeCycle(cycle);
                if (cycle_signatures.insert(signature).second) {
                    cycles.push_back(std::move(cycle));
                }
            }
        }
    }

    color[node] = 2;
}

std::vector<std::unordered_set<std::string>> DependencyGraph::FindStronglyConnectedComponents() const {
    std::vector<std::unordered_set<std::string>> components;
    std::unordered_map<std::string, int> index_map;
    std::unordered_map<std::string, int> low_link;
    std::vector<std::string> stack;
    std::unordered_set<std::string> on_stack;
    int current_index = 0;

    index_map.reserve(graph_.size());
    low_link.reserve(graph_.size());
    stack.reserve(graph_.size());
    on_stack.reserve(graph_.size());

    for (const auto& [node, _] : graph_) {
        if (index_map.find(node) == index_map.end()) {
            FindStronglyConnectedComponentsDFS(
                node, current_index, index_map, low_link, stack, on_stack, components);
        }
    }

    return components;
}

void DependencyGraph::FindStronglyConnectedComponentsDFS(
    const std::string& node,
    int& current_index,
    std::unordered_map<std::string, int>& index_map,
    std::unordered_map<std::string, int>& low_link,
    std::vector<std::string>& stack,
    std::unordered_set<std::string>& on_stack,
    std::vector<std::unordered_set<std::string>>& components) const {
    index_map[node] = current_index;
    low_link[node] = current_index;
    ++current_index;
    stack.push_back(node);
    on_stack.insert(node);

    auto graph_it = graph_.find(node);
    if (graph_it != graph_.end()) {
        for (const auto& neighbor : graph_it->second) {
            if (index_map.find(neighbor) == index_map.end()) {
                FindStronglyConnectedComponentsDFS(
                    neighbor, current_index, index_map, low_link, stack, on_stack, components);
                low_link[node] = std::min(low_link[node], low_link[neighbor]);
            } else if (on_stack.find(neighbor) != on_stack.end()) {
                low_link[node] = std::min(low_link[node], index_map[neighbor]);
            }
        }
    }

    if (low_link[node] != index_map[node]) {
        return;
    }

    std::unordered_set<std::string> component;
    while (!stack.empty()) {
        std::string current = std::move(stack.back());
        stack.pop_back();
        on_stack.erase(current);
        component.insert(current);
        if (current == node) {
            break;
        }
    }
    components.push_back(std::move(component));
}

// ============================================================================
// Edge / dependency queries
// ============================================================================

bool DependencyGraph::HasDirectEdge(const std::string& from, const std::string& to) const {
    auto adjacency_it = adjacency_set_.find(from);
    if (adjacency_it == adjacency_set_.end()) {
        return false;
    }
    return adjacency_it->second.find(to) != adjacency_it->second.end();
}

bool DependencyGraph::HasTransitiveDependency(const std::string& from, const std::string& to) const {
    const auto& transitive_deps = GetTransitiveDependenciesRef(from);
    return transitive_deps.find(to) != transitive_deps.end();
}

int DependencyGraph::GetDependencyDepth(const std::string& target) const {
    auto it = graph_.find(target);
    if (it == graph_.end()) {
        return -1;
    }

    std::unordered_map<std::string, int> memo;
    std::unordered_set<std::string> visiting;

    std::function<int(const std::string&)> dfs = [&](const std::string& node) -> int {
        auto memo_it = memo.find(node);
        if (memo_it != memo.end()) {
            return memo_it->second;
        }
        if (!visiting.insert(node).second) {
            return 0;
        }

        int max_depth = 0;
        auto graph_it = graph_.find(node);
        if (graph_it != graph_.end()) {
            for (const auto& dep : graph_it->second) {
                max_depth = std::max(max_depth, 1 + dfs(dep));
            }
        }

        visiting.erase(node);
        memo[node] = max_depth;
        return max_depth;
    };

    return dfs(target);
}

const std::unordered_set<std::string>& DependencyGraph::GetTransitiveDependencies(
    const std::string& target) const {
    return GetTransitiveDependenciesRef(target);
}

const std::vector<std::string>& DependencyGraph::GetDirectDependencies(const std::string& target) const {
    static const std::vector<std::string> empty_deps;

    auto it = graph_.find(target);
    if (it != graph_.end()) {
        return it->second;
    }

    return empty_deps;
}

const std::unordered_set<std::string>& DependencyGraph::GetReverseDependencies(
    const std::string& target) const {
    auto it = reverse_deps_cache_.find(target);
    if (it != reverse_deps_cache_.end()) {
        return it->second;
    }
    return empty_dependency_set_;
}

// ============================================================================
// Transitive dependency BFS – uses id-based adjacency (opt 4)
// ============================================================================

std::unordered_set<std::string> DependencyGraph::ComputeTransitiveDepsBFS(
    const std::string& target) const {

    const size_t target_id = GetNodeId(target);
    if (target_id == static_cast<size_t>(-1) || target_id >= adjacency_ids_.size()) {
        return {};
    }

    const auto& direct = adjacency_ids_[target_id];
    std::unordered_set<std::string> result;
    result.reserve(direct.size() * 2 + 1);

    // id-based BFS – avoids all string hashing in the hot loop
    std::vector<size_t> queue;
    queue.reserve(direct.size() * 2 + 1);
    std::vector<std::uint8_t> visited(node_names_.size(), 0);

    for (const size_t dep_id : direct) {
        if (dep_id < visited.size() && visited[dep_id] == 0) {
            visited[dep_id] = 1;
            queue.push_back(dep_id);
        }
    }

    size_t cursor = 0;
    while (cursor < queue.size()) {
        const size_t current = queue[cursor++];
        if (current >= node_names_.size()) {
            continue;
        }
        result.insert(node_names_[current]);

        if (current >= adjacency_ids_.size()) {
            continue;
        }

        // Inner loop operates entirely on size_t indices – no string ops
        for (const size_t dep_id : adjacency_ids_[current]) {
            if (dep_id < visited.size() && visited[dep_id] == 0) {
                visited[dep_id] = 1;
                queue.push_back(dep_id);
            }
        }
    }

    return result;
}

const std::unordered_set<std::string>& DependencyGraph::GetTransitiveDependenciesRef(
    const std::string& target) const {
    // Fast-path: shared lock for cache lookup (read-heavy access)
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        auto cache_it = transitive_deps_cache_.find(target);
        if (cache_it != transitive_deps_cache_.end()) {
            return cache_it->second;
        }
    }

    // BFS computation outside the lock -- only reads immutable adjacency_ids_
    auto result = ComputeTransitiveDepsBFS(target);

    // Exclusive lock to write into cache
    std::unique_lock<std::shared_mutex> exclusive_lock(cache_mutex_);
    // Double-check: another thread may have populated it while we computed
    auto existing = transitive_deps_cache_.find(target);
    if (existing != transitive_deps_cache_.end()) {
        return existing->second;
    }
    auto [inserted_it, _] = transitive_deps_cache_.emplace(target, std::move(result));
    return inserted_it->second;
}

// ============================================================================
// Unused dependency analysis (unchanged logic)
// ============================================================================

std::vector<std::string> DependencyGraph::FindUnusedDependencies(const std::string& target) const {
    std::vector<std::string> unused_deps;

    auto it = graph_.find(target);
    if (it == graph_.end()) {
        return unused_deps;
    }

    unused_deps.reserve(it->second.size());

    // Snapshot source_analyzer_ pointer under shared lock
    SourceAnalyzer* sa = nullptr;
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        sa = source_analyzer_;
    }

    if (sa) {
        for (const auto& direct_dep : it->second) {
            if (!IsDependencyTrulyNeeded(target, direct_dep)) {
                unused_deps.push_back(direct_dep);
            }
        }
    } else {
        for (const auto& declared_dep : it->second) {
            if (!IsDependencyUsed(declared_dep, target)) {
                unused_deps.push_back(declared_dep);
            }
        }
    }

    return unused_deps;
}

bool DependencyGraph::IsDependencyTrulyNeeded(const std::string& target,
                                            const std::string& dependency) const {
    // Read source_analyzer_ pointer under shared lock
    SourceAnalyzer* sa = nullptr;
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        sa = source_analyzer_;
    }

    if (sa && !sa->IsDependencyNeeded(target, dependency)) {
        return IsDependencyNeededByTransitiveDeps(target, dependency);
    }
    return true;
}

bool DependencyGraph::IsDependencyNeededByTransitiveDeps(const std::string& target,
                                                       const std::string& dependency) const {
    // Fast-path: shared lock for cache lookup
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        const auto target_cache_it = dependency_need_cache_.find(target);
        if (target_cache_it != dependency_need_cache_.end()) {
            const auto cached_it = target_cache_it->second.find(dependency);
            if (cached_it != target_cache_it->second.end()) {
                return cached_it->second;
            }
        }
    }

    auto target_deps_it = graph_.find(target);
    if (target_deps_it == graph_.end()) {
        return false;
    }

    // source_analyzer_ pointer read -- safe because SetSourceAnalyzer uses exclusive lock
    SourceAnalyzer* sa = nullptr;
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        sa = source_analyzer_;
    }

    for (const auto& direct_dep : target_deps_it->second) {
        if (direct_dep == dependency) continue;

        const auto& transitive_deps = GetTransitiveDependenciesRef(direct_dep);
        if (transitive_deps.find(dependency) != transitive_deps.end()) {
            if (sa) {
                if (sa->IsDependencyNeeded(direct_dep, dependency)) {
                    std::unique_lock<std::shared_mutex> exclusive_lock(cache_mutex_);
                    dependency_need_cache_[target][dependency] = true;
                    return true;
                }
            }
        }
    }

    {
        std::unique_lock<std::shared_mutex> exclusive_lock(cache_mutex_);
        dependency_need_cache_[target][dependency] = false;
    }
    return false;
}

bool DependencyGraph::IsDependencyUsed(const std::string& dependency,
                                     const std::string& exclude_target) const {
    auto reverse_it = reverse_deps_cache_.find(dependency);
    if (reverse_it == reverse_deps_cache_.end()) {
        return false;
    }

    const auto& reverse_deps = reverse_it->second;

    for (const auto& depender : reverse_deps) {
        if (depender != exclude_target) {
            return true;
        }
    }

    return false;
}

std::vector<RemovableDependency> DependencyGraph::FindAllUnusedDependencies() const {
    std::vector<RemovableDependency> all_unused_deps;

    size_t total_deps = 0;
    for (const auto& [_, deps] : graph_) {
        total_deps += deps.size();
    }

    all_unused_deps.reserve(total_deps / 4);

    // Snapshot source_analyzer_ to determine confidence level consistently
    SourceAnalyzer* sa = nullptr;
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        sa = source_analyzer_;
    }

    for (const auto& [target_name, _] : graph_) {
        std::vector<std::string> unused_deps = FindUnusedDependencies(target_name);
        if (!unused_deps.empty()) {
            const size_t current_size = all_unused_deps.size();
            all_unused_deps.resize(current_size + unused_deps.size());

            auto it = all_unused_deps.begin() + current_size;
            for (const auto& unused_dep : unused_deps) {
                it->from_target = target_name;
                it->to_target = unused_dep;
                it->reason = "Dependency is not used by source code";
                it->confidence = sa ? ConfidenceLevel::HIGH : ConfidenceLevel::MEDIUM;
                ++it;
            }
        }
    }

    if (all_unused_deps.capacity() > all_unused_deps.size() * 1.5) {
        all_unused_deps.shrink_to_fit();
    }

    return all_unused_deps;
}

std::vector<std::string> DependencyGraph::FindTransitiveRedundantDependencies(const std::string& target) const {
    std::vector<std::string> redundant_deps;

    auto it = graph_.find(target);
    if (it == graph_.end()) {
        return redundant_deps;
    }

    for (const auto& direct_dep : it->second) {
        for (const auto& other_dep : it->second) {
            if (other_dep == direct_dep) continue;

            const auto& other_transitive = GetTransitiveDependenciesRef(other_dep);
            if (other_transitive.find(direct_dep) != other_transitive.end()) {
                if (source_analyzer_) {
                    if (!source_analyzer_->IsDependencyNeeded(target, direct_dep) &&
                        !IsDependencyNeededByTransitiveDeps(target, direct_dep)) {
                        redundant_deps.push_back(direct_dep);
                    }
                } else {
                    redundant_deps.push_back(direct_dep);
                }
                break;
            }
        }
    }

    return redundant_deps;
}

std::string DependencyGraph::CanonicalizeCycle(const std::vector<std::string>& cycle) const {
    if (cycle.empty()) {
        return "";
    }

    std::vector<std::string> normalized = cycle;
    if (normalized.size() > 1 && normalized.front() == normalized.back()) {
        normalized.pop_back();
    }

    if (normalized.empty()) {
        return "";
    }

    auto min_it = std::min_element(normalized.begin(), normalized.end());
    std::rotate(normalized.begin(), min_it, normalized.end());

    std::ostringstream os;
    for (size_t index = 0; index < normalized.size(); ++index) {
        if (index > 0) {
            os << "->";
        }
        os << normalized[index];
    }
    return os.str();
}

// ============================================================================
// Optimization 1: Parallel precompute of all transitive dependencies
// ============================================================================

void DependencyGraph::PrecomputeAllTransitiveDependencies() {
    // Collect all node names that exist in the graph, skipping already-cached nodes
    std::vector<std::string> nodes;
    nodes.reserve(graph_.size());
    {
        std::shared_lock<std::shared_mutex> shared_lock(cache_mutex_);
        for (const auto& [node, _] : graph_) {
            if (transitive_deps_cache_.find(node) == transitive_deps_cache_.end()) {
                nodes.push_back(node);
            }
        }
    }

    if (nodes.empty()) {
        return;
    }

    // Determine batch size based on hardware concurrency
    const unsigned int hw_threads = std::max(2u, std::thread::hardware_concurrency());
    const size_t batch_size = std::max<size_t>(1, nodes.size() / hw_threads);

    std::vector<std::future<std::vector<std::pair<std::string, std::unordered_set<std::string>>>>> futures;

    for (size_t i = 0; i < nodes.size(); i += batch_size) {
        const size_t end = std::min(i + batch_size, nodes.size());
        std::vector<std::string> batch(nodes.begin() + i, nodes.begin() + end);

        futures.push_back(std::async(std::launch::async,
            [this](std::vector<std::string> batch_nodes)
            -> std::vector<std::pair<std::string, std::unordered_set<std::string>>> {
                std::vector<std::pair<std::string, std::unordered_set<std::string>>> results;
                results.reserve(batch_nodes.size());
                for (const auto& node : batch_nodes) {
                    // ComputeTransitiveDepsBFS only reads immutable structures
                    results.emplace_back(node, ComputeTransitiveDepsBFS(node));
                }
                return results;
            },
            std::move(batch)));
    }

    // Merge results into cache under exclusive lock
    for (auto& f : futures) {
        auto batch_results = f.get();
        std::unique_lock<std::shared_mutex> lock(cache_mutex_);
        for (auto& [node, deps] : batch_results) {
            transitive_deps_cache_.emplace(std::move(node), std::move(deps));
        }
    }
}

// ============================================================================
// Optimization 2: Create filtered subgraph
// ============================================================================

std::unique_ptr<DependencyGraph> DependencyGraph::CreateFilteredGraph(
    const std::vector<std::string>& include_targets) const {

    // Build the set of targets that should appear in the subgraph:
    //  - the explicitly requested targets (if they exist in the original graph)
    //  - their direct dependencies
    std::unordered_set<std::string> subgraph_nodes;
    subgraph_nodes.reserve(include_targets.size() * 4);

    for (const auto& target : include_targets) {
        auto it = graph_.find(target);
        if (it == graph_.end()) {
            continue;
        }
        subgraph_nodes.insert(target);
        for (const auto& dep : it->second) {
            subgraph_nodes.insert(dep);
        }
    }

    // Build a BazelTarget map for the filtered set
    std::unordered_map<std::string, BazelTarget> filtered_targets;
    filtered_targets.reserve(subgraph_nodes.size());

    for (const auto& name : subgraph_nodes) {
        BazelTarget bt;
        bt.name = name;

        auto graph_it = graph_.find(name);
        if (graph_it != graph_.end()) {
            // Copy only deps that are also in the subgraph
            bt.deps.reserve(graph_it->second.size());
            for (const auto& dep : graph_it->second) {
                if (subgraph_nodes.count(dep)) {
                    bt.deps.push_back(dep);
                }
            }
        }

        auto targets_it = graph_targets_.find(name);
        if (targets_it != graph_targets_.end()) {
            bt.path = targets_it->second.path;
            bt.full_label = targets_it->second.full_label;
            bt.rule_type = targets_it->second.rule_type;
            bt.srcs = targets_it->second.srcs;
            bt.hdrs = targets_it->second.hdrs;
        }

        filtered_targets[name] = std::move(bt);
    }

    // Use the skip-build constructor: graph_targets_ is bound to owned_targets_ (empty).
    // Then we populate owned_targets_ and build.  This is safe because graph_targets_
    // always refers to the same object (owned_targets_) throughout the object lifetime.
    auto* graph = new DependencyGraph(std::unordered_map<std::string, BazelTarget>{}, true);
    const_cast<std::unordered_map<std::string, BazelTarget>&>(graph->owned_targets_) =
        std::move(filtered_targets);

    graph->BuildGraph();
    graph->BuildReverseDependencies();

    return std::unique_ptr<DependencyGraph>(graph);
}

// ============================================================================
// Optimization 3: Impact analysis of removing an edge
// ============================================================================

void DependencyGraph::FindAllSimplePaths(
    const std::string& from, const std::string& to,
    std::unordered_set<std::string>& visited,
    std::vector<std::string>& path,
    std::vector<std::vector<std::string>>& result,
    size_t max_paths) const {

    visited.insert(from);
    path.push_back(from);

    if (from == to) {
        result.push_back(path);
    } else if (result.size() < max_paths) {
        auto it = graph_.find(from);
        if (it != graph_.end()) {
            for (const auto& neighbor : it->second) {
                if (visited.find(neighbor) == visited.end()) {
                    FindAllSimplePaths(neighbor, to, visited, path, result, max_paths);
                    if (result.size() >= max_paths) {
                        break;
                    }
                }
            }
        }
    }

    path.pop_back();
    visited.erase(from);
}

DependencyGraph::ImpactAnalysis DependencyGraph::AnalyzeImpactOfRemoval(
    const std::string& from, const std::string& to) const {

    ImpactAnalysis analysis;

    // Validate the edge exists
    if (!HasDirectEdge(from, to)) {
        return analysis;
    }

    // 1. Compute all transitive dependents of 'to' – anyone who depends on 'to'
    //    (directly or transitively) through reverse deps.
    // 2. Find paths from 'from' to 'to' that do NOT use the direct edge from->to.

    // ---- affected_targets: direct dependents of 'to' (reverse deps of 'to')
    //      that reach 'to' only through 'from'.
    auto reverse_it = reverse_deps_cache_.find(to);
    if (reverse_it != reverse_deps_cache_.end()) {
        analysis.affected_targets.reserve(reverse_it->second.size());
        for (const auto& depender : reverse_it->second) {
            analysis.affected_targets.push_back(depender);
        }
    }

    // ---- downstream_count: BFS from 'to' in the forward direction gives all
    //      transitive deps of 'to'.  Anyone who transitively depends on 'from'
    //      and whose path goes through 'to' would be affected.
    //      We count all transitive dependents of 'to' (reverse-BFS from 'to').
    {
        // Reverse-BFS from 'to' to find all nodes that transitively depend on 'to'
        std::unordered_set<std::string> visited;
        std::vector<std::string> queue;
        queue.push_back(to);
        visited.insert(to);

        size_t cursor = 0;
        while (cursor < queue.size()) {
            const auto& current = queue[cursor++];

            // Find all nodes that have 'current' as a direct dependency
            auto rev_it = reverse_deps_cache_.find(current);
            if (rev_it != reverse_deps_cache_.end()) {
                for (const auto& depender : rev_it->second) {
                    if (visited.insert(depender).second) {
                        queue.push_back(depender);
                    }
                }
            }
        }
        // Subtract 1 because 'to' itself is included
        analysis.downstream_count = visited.size() > 0 ? visited.size() - 1 : 0;
    }

    // ---- critical_paths_affected: find paths from 'from' to 'to' that are
    //      now the only remaining paths after removing the direct edge.
    //      We look for all paths from 'from' to 'to' that don't use the direct edge.
    {
        // Do a DFS from 'from' to 'to', skipping the direct edge from->to
        // If no alternative paths exist, the edge is on a critical path.
        std::vector<std::vector<std::string>> alternative_paths;
        std::unordered_set<std::string> visited;
        std::vector<std::string> path;

        // Custom DFS that skips the direct from->to edge
        visited.insert(from);
        path.push_back(from);

        auto it = graph_.find(from);
        if (it != graph_.end()) {
            for (const auto& neighbor : it->second) {
                if (neighbor == to) {
                    continue; // Skip the direct edge being removed
                }
                if (visited.find(neighbor) == visited.end()) {
                    FindAllSimplePaths(neighbor, to, visited, path,
                                      alternative_paths, /*max_paths=*/10);
                }
            }
        }

        if (alternative_paths.empty()) {
            // No alternative path exists – the edge is critical
            analysis.critical_paths_affected.push_back(from + " -> " + to);
        }

        // Also check which targets that depend on 'from' lose their path to 'to'
        // through 'from' if the edge is removed.
        const auto& from_transitive = GetTransitiveDependenciesRef(from);
        if (from_transitive.find(to) != from_transitive.end()) {
            // 'to' is in transitive deps of 'from'.  Check if removing the direct
            // edge breaks this reachability.
            if (alternative_paths.empty()) {
                // All transitive dependents of 'from' that relied on this path
                // are affected.
                auto from_reverse_it = reverse_deps_cache_.find(from);
                if (from_reverse_it != reverse_deps_cache_.end()) {
                    for (const auto& depender : from_reverse_it->second) {
                        const auto& dep_transitive = GetTransitiveDependenciesRef(depender);
                        if (dep_transitive.find(to) != dep_transitive.end()) {
                            analysis.critical_paths_affected.push_back(
                                depender + " -> " + from + " -> ... -> " + to);
                        }
                    }
                }
            }
        }
    }

    return analysis;
}

// ============================================================================
// Optimization 5: Graph metrics
// ============================================================================

DependencyGraph::GraphMetrics DependencyGraph::ComputeMetrics() const {
    GraphMetrics metrics{};
    metrics.node_count = graph_.size();

    size_t total_fan_out = 0;
    size_t max_fan_out = 0;
    std::string max_fan_out_node;

    for (const auto& [node, deps] : graph_) {
        const size_t fan = deps.size();
        metrics.edge_count += fan;
        total_fan_out += fan;

        if (fan > max_fan_out) {
            max_fan_out = fan;
            max_fan_out_node = node;
        }
    }

    metrics.max_fan_out = max_fan_out;
    metrics.max_fan_out_node = std::move(max_fan_out_node);
    metrics.avg_fan_out = metrics.node_count > 0
        ? static_cast<size_t>(std::round(static_cast<double>(total_fan_out) /
                                         static_cast<double>(metrics.node_count)))
        : 0;

    // Compute cycle count
    const auto cycles = FindCycles();
    metrics.cycle_count = cycles.size();

    // Graph density: |E| / (|V| * (|V| - 1)) for directed graph
    if (metrics.node_count > 1) {
        const double max_edges = static_cast<double>(metrics.node_count) *
                                 static_cast<double>(metrics.node_count - 1);
        metrics.density = static_cast<double>(metrics.edge_count) / max_edges;
    } else {
        metrics.density = 0.0;
    }

    return metrics;
}

// ============================================================================
// Optimization 6: JSON serialization / deserialization
// ============================================================================

// Minimal JSON escaping – sufficient for target names and dependency strings.
static std::string JsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                    out += buf;
                } else {
                    out.push_back(c);
                }
                break;
        }
    }
    return out;
}

std::string DependencyGraph::SerializeToJson() const {
    std::ostringstream os;
    os << "{\"nodes\":[";

    bool first_node = true;
    for (const auto& [name, deps] : graph_) {
        if (!first_node) {
            os << ",";
        }
        first_node = false;

        os << "{\"name\":\"" << JsonEscape(name) << "\"";

        // Include BazelTarget metadata if available
        auto t_it = graph_targets_.find(name);
        if (t_it != graph_targets_.end()) {
            const auto& t = t_it->second;
            os << ",\"path\":\"" << JsonEscape(t.path) << "\"";
            os << ",\"full_label\":\"" << JsonEscape(t.full_label) << "\"";
            os << ",\"rule_type\":\"" << JsonEscape(t.rule_type) << "\"";

            // sources
            os << ",\"srcs\":[";
            for (size_t i = 0; i < t.srcs.size(); ++i) {
                if (i > 0) os << ",";
                os << "\"" << JsonEscape(t.srcs[i]) << "\"";
            }
            os << "]";

            // headers
            os << ",\"hdrs\":[";
            for (size_t i = 0; i < t.hdrs.size(); ++i) {
                if (i > 0) os << ",";
                os << "\"" << JsonEscape(t.hdrs[i]) << "\"";
            }
            os << "]";
        }

        // deps
        os << ",\"deps\":[";
        for (size_t i = 0; i < deps.size(); ++i) {
            if (i > 0) os << ",";
            os << "\"" << JsonEscape(deps[i]) << "\"";
        }
        os << "]}";
    }

    os << "]}";
    return os.str();
}

// Minimal JSON string parser – returns the string and advances pos past the closing quote.
static std::string JsonParseString(const std::string& json, size_t& pos) {
    assert(json[pos] == '"');
    ++pos; // skip opening quote

    std::string result;
    while (pos < json.size() && json[pos] != '"') {
        if (json[pos] == '\\' && pos + 1 < json.size()) {
            ++pos;
            switch (json[pos]) {
                case '"':  result += '"';  break;
                case '\\': result += '\\'; break;
                case '/':  result += '/';  break;
                case 'b':  result += '\b'; break;
                case 'f':  result += '\f'; break;
                case 'n':  result += '\n'; break;
                case 'r':  result += '\r'; break;
                case 't':  result += '\t'; break;
                case 'u': {
                    // Parse 4 hex digits for \uXXXX
                    if (pos + 4 < json.size()) {
                        std::string hex = json.substr(pos + 1, 4);
                        unsigned int cp = static_cast<unsigned int>(std::stoul(hex, nullptr, 16));
                        if (cp < 0x80) {
                            result += static_cast<char>(cp);
                        } else if (cp < 0x800) {
                            result += static_cast<char>(0xC0 | (cp >> 6));
                            result += static_cast<char>(0x80 | (cp & 0x3F));
                        } else {
                            result += static_cast<char>(0xE0 | (cp >> 12));
                            result += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                            result += static_cast<char>(0x80 | (cp & 0x3F));
                        }
                        pos += 4;
                    }
                    break;
                }
                default:   result += json[pos]; break;
            }
        } else {
            result += json[pos];
        }
        ++pos;
    }
    if (pos < json.size()) {
        ++pos; // skip closing quote
    }
    return result;
}

// Skip whitespace
static void SkipWs(const std::string& json, size_t& pos) {
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' ||
           json[pos] == '\n' || json[pos] == '\r')) {
        ++pos;
    }
}

// Parse a JSON array of strings
static std::vector<std::string> JsonParseStringArray(const std::string& json, size_t& pos) {
    assert(json[pos] == '[');
    ++pos;
    std::vector<std::string> result;
    SkipWs(json, pos);
    if (pos < json.size() && json[pos] == ']') {
        ++pos;
        return result;
    }
    while (pos < json.size()) {
        SkipWs(json, pos);
        if (json[pos] == '"') {
            result.push_back(JsonParseString(json, pos));
        }
        SkipWs(json, pos);
        if (json[pos] == ',') {
            ++pos;
        } else if (json[pos] == ']') {
            ++pos;
            break;
        }
    }
    return result;
}

std::unique_ptr<DependencyGraph> DependencyGraph::DeserializeFromJson(const std::string& json) {
    // Create a graph with skip_build = true, owning its own targets
    auto graph = std::unique_ptr<DependencyGraph>(
        new DependencyGraph(std::unordered_map<std::string, BazelTarget>{}, true));

    size_t pos = 0;
    SkipWs(json, pos);

    // Expect {"nodes":
    if (json[pos] == '{') ++pos;
    SkipWs(json, pos);

    auto& targets = const_cast<std::unordered_map<std::string, BazelTarget>&>(graph->owned_targets_);

    // Find "nodes" key
    while (pos < json.size()) {
        SkipWs(json, pos);
        if (json[pos] != '"') { ++pos; continue; }
        std::string key = JsonParseString(json, pos);
        SkipWs(json, pos);
        if (json[pos] == ':') ++pos;
        SkipWs(json, pos);

        if (key == "nodes") {
            // Parse array of node objects
            assert(json[pos] == '[');
            ++pos;

            SkipWs(json, pos);
            if (json[pos] == ']') {
                ++pos;
                break;
            }

            while (pos < json.size()) {
                SkipWs(json, pos);
                if (json[pos] == ']') { ++pos; break; }
                if (json[pos] == ',') { ++pos; continue; }
                if (json[pos] != '{') { ++pos; continue; }

                ++pos; // skip '{'
                BazelTarget bt;
                std::string node_name;

                while (pos < json.size()) {
                    SkipWs(json, pos);
                    if (json[pos] == '}') { ++pos; break; }
                    if (json[pos] == ',') { ++pos; continue; }
                    if (json[pos] != '"') { ++pos; continue; }

                    std::string field = JsonParseString(json, pos);
                    SkipWs(json, pos);
                    if (json[pos] == ':') ++pos;
                    SkipWs(json, pos);

                    if (field == "name") {
                        node_name = JsonParseString(json, pos);
                        bt.name = node_name;
                    } else if (field == "path") {
                        bt.path = JsonParseString(json, pos);
                    } else if (field == "full_label") {
                        bt.full_label = JsonParseString(json, pos);
                    } else if (field == "rule_type") {
                        bt.rule_type = JsonParseString(json, pos);
                    } else if (field == "deps") {
                        bt.deps = JsonParseStringArray(json, pos);
                    } else if (field == "srcs") {
                        bt.srcs = JsonParseStringArray(json, pos);
                    } else if (field == "hdrs") {
                        bt.hdrs = JsonParseStringArray(json, pos);
                    } else {
                        // Skip unknown value
                        if (json[pos] == '"') {
                            JsonParseString(json, pos);
                        } else if (json[pos] == '[') {
                            JsonParseStringArray(json, pos);
                        } else if (json[pos] == '{') {
                            // Skip nested object
                            int depth = 1;
                            ++pos;
                            while (pos < json.size() && depth > 0) {
                                if (json[pos] == '{') ++depth;
                                else if (json[pos] == '}') --depth;
                                ++pos;
                            }
                        } else {
                            // Skip number / literal
                            while (pos < json.size() && json[pos] != ',' &&
                                   json[pos] != '}' && json[pos] != ']') {
                                ++pos;
                            }
                        }
                    }
                }

                if (!node_name.empty()) {
                    targets[node_name] = std::move(bt);
                }
            }
        } else {
            // Skip value for unknown keys
            if (json[pos] == '"') {
                JsonParseString(json, pos);
            } else if (json[pos] == '[') {
                int depth = 1;
                ++pos;
                while (pos < json.size() && depth > 0) {
                    if (json[pos] == '[') ++depth;
                    else if (json[pos] == ']') --depth;
                    ++pos;
                }
            } else if (json[pos] == '{') {
                int depth = 1;
                ++pos;
                while (pos < json.size() && depth > 0) {
                    if (json[pos] == '{') ++depth;
                    else if (json[pos] == '}') --depth;
                    ++pos;
                }
            } else {
                while (pos < json.size() && json[pos] != ',' && json[pos] != '}') {
                    ++pos;
                }
            }
        }

        SkipWs(json, pos);
        if (json[pos] == ',') ++pos;
        SkipWs(json, pos);
        if (json[pos] == '}') { ++pos; break; }
    }

    graph->BuildGraph();
    graph->BuildReverseDependencies();
    return graph;
}
