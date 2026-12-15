#ifndef DEPENDENCY_GRAPH_H
#define DEPENDENCY_GRAPH_H

#include <vector>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <queue>
#include <set>
#include <fstream>
#include <string_view>
#include <memory>
#include <future>
#include <mutex>
#include <shared_mutex>
#include <cstdint>

#include "analysis/SourceAnalyzer.h"

class DependencyGraph {
public:
    // ---- 新增公开数据结构 ----

    // 依赖边移除的影响分析结果
    struct ImpactAnalysis {
        std::vector<std::string> affected_targets;       // 直接受影响的下游目标
        size_t downstream_count;                          // 所有下游目标计数（含传递）
        std::vector<std::string> critical_paths_affected; // 被阻断的关键路径
    };

    // 图度量指标
    struct GraphMetrics {
        size_t node_count;           // 节点数
        size_t edge_count;           // 边数
        size_t avg_fan_out;          // 平均扇出（四舍五入）
        size_t max_fan_out;          // 最大扇出
        std::string max_fan_out_node;// 最大扇出节点名
        size_t cycle_count;          // 环数量
        double density;              // 图密度 (edges / (nodes*(nodes-1)))
    };

    explicit DependencyGraph(const std::unordered_map<std::string, BazelTarget>& targets);

    // 禁用拷贝和移动（graph_targets_ 是引用成员，移动后可能悬空）
    DependencyGraph(const DependencyGraph&) = delete;
    DependencyGraph& operator=(const DependencyGraph&) = delete;
    DependencyGraph(DependencyGraph&&) = delete;
    DependencyGraph& operator=(DependencyGraph&&) = delete;

    // ---- 原有公共 API（保持不变） ----

    // 图分析功能
    std::vector<std::vector<std::string>> FindCycles() const;

    // 获取传递依赖
    const std::unordered_set<std::string>& GetTransitiveDependencies(const std::string& target) const;

    // 查找未使用的依赖
    std::vector<std::string> FindUnusedDependencies(const std::string& target) const;

    // 查找所有未使用依赖
    std::vector<RemovableDependency> FindAllUnusedDependencies() const;

    // 获取直接依赖
    const std::vector<std::string>& GetDirectDependencies(const std::string& target) const;

    // 检查是否存在直接边
    bool HasDirectEdge(const std::string& from, const std::string& to) const;

    // 检查是否存在传递依赖路径
    bool HasTransitiveDependency(const std::string& from, const std::string& to) const;

    // 获取目标到叶子的最大依赖深度；未知目标返回 -1
    int GetDependencyDepth(const std::string& target) const;

    // 未使用依赖检测相关
    const std::unordered_set<std::string>& GetReverseDependencies(const std::string& target) const;

    // 设置源码分析器
    void SetSourceAnalyzer(SourceAnalyzer* source_analyzer) const;

    // ---- 新增公共方法 ----

    // 1. 并行预计算所有节点的传递依赖
    void PrecomputeAllTransitiveDependencies();

    // 2. 创建包含指定目标及其直接依赖的子图
    std::unique_ptr<DependencyGraph> CreateFilteredGraph(
        const std::vector<std::string>& include_targets) const;

    // 3. 分析移除某条依赖边的影响
    ImpactAnalysis AnalyzeImpactOfRemoval(
        const std::string& from, const std::string& to) const;

    // 5. 计算图度量指标
    GraphMetrics ComputeMetrics() const;

    // 6. 序列化 / 反序列化
    std::string SerializeToJson() const;
    static std::unique_ptr<DependencyGraph> DeserializeFromJson(const std::string& json);

private:
    // 源代码分析器，仅用于未使用依赖的代码级判定
    mutable SourceAnalyzer* source_analyzer_;

    // 目标名称到 BazelTarget 的只读映射
    const std::unordered_map<std::string, BazelTarget> owned_targets_;
    const std::unordered_map<std::string, BazelTarget>& graph_targets_;

    // 字符串级依赖图：保留对外接口和报告生成所需的 target 名称
    std::unordered_map<std::string, std::vector<std::string>> graph_;
    // 直接边快速查找：避免高频 direct-edge 判断退化成线性扫描
    std::unordered_map<std::string, std::unordered_set<std::string>> adjacency_set_;
    // 节点 ID 索引：为内部 BFS / 后续图算法优化提供整数邻接表
    std::vector<std::string> node_names_;
    std::unordered_map<std::string, size_t> node_ids_;
    std::vector<std::vector<size_t>> adjacency_ids_;

    // 反向依赖关系缓存：dependency -> dependers
    mutable std::unordered_map<std::string, std::unordered_set<std::string>> reverse_deps_cache_;

    // 传递依赖缓存：target -> all reachable dependency names
    mutable std::unordered_map<std::string, std::unordered_set<std::string>> transitive_deps_cache_;
    mutable std::unordered_set<std::string> empty_dependency_set_;
    // target + dependency 粒度的"传递依赖是否真正需要"缓存
    mutable std::unordered_map<std::string, std::unordered_map<std::string, bool>> dependency_need_cache_;

    // -----------------------------------------------------------------------
    // Thread safety for mutable caches:
    //
    // cache_mutex_ (std::shared_mutex): protects all mutable caches above
    //   (transitive_deps_cache_, dependency_need_cache_, source_analyzer_).
    //   reverse_deps_cache_ is populated in BuildReverseDependencies() during
    //   construction and is effectively immutable afterward, so it needs no
    //   runtime synchronization for reads.
    //
    //   Shared (reader) lock: all cache lookup paths.
    //   Exclusive (writer) lock: cache population / mutation.
    //
    //   The old transitive_cache_mutex_ has been replaced by cache_mutex_ to
    //   provide a single, unified lock for all mutable cache state.
    // -----------------------------------------------------------------------
    mutable std::shared_mutex cache_mutex_;

    // 内部使用：跳过 BuildGraph 的构造函数（CreateFilteredGraph / DeserializeFromJson 使用）
    explicit DependencyGraph(const std::unordered_map<std::string, BazelTarget>& targets,
                             bool /* skip_build */);

    // 构建依赖图
    void BuildGraph();

    // 构建反向依赖关系缓存
    void BuildReverseDependencies();

    // 简化依赖名称
    std::string SimplifyDependencyName(const std::string& dep) const;
    size_t GetOrCreateNodeId(const std::string& node_name);
    size_t GetNodeId(const std::string& node_name) const;
    const std::unordered_set<std::string>& GetTransitiveDependenciesRef(const std::string& target) const;

    // 基于 ID 的 BFS 传递依赖（无锁版本，线程安全因为只读 adjacency_ids_）
    std::unordered_set<std::string> ComputeTransitiveDepsBFS(
        const std::string& target) const;

    // 循环检测相关
    void FindCyclesDFS(
        const std::string& node,
        std::unordered_map<std::string, int>& color,
        std::unordered_map<std::string, std::string>& parent,
        std::vector<std::vector<std::string>>& cycles,
        std::set<std::string>& cycle_signatures,
        const std::unordered_set<std::string>* allowed_nodes = nullptr) const;
    std::string CanonicalizeCycle(const std::vector<std::string>& cycle) const;
    std::vector<std::unordered_set<std::string>> FindStronglyConnectedComponents() const;
    void FindStronglyConnectedComponentsDFS(
        const std::string& node,
        int& current_index,
        std::unordered_map<std::string, int>& index_map,
        std::unordered_map<std::string, int>& low_link,
        std::vector<std::string>& stack,
        std::unordered_set<std::string>& on_stack,
        std::vector<std::unordered_set<std::string>>& components) const;
    // 检查依赖是否被使用
    bool IsDependencyUsed(const std::string& dependency, const std::string& exclude_target) const;

    // 检查传递依赖是否真正需要
    bool IsDependencyTrulyNeeded(const std::string& target, const std::string& dependency) const;

    // 检查依赖是否被传递依赖需要
    bool IsDependencyNeededByTransitiveDeps(const std::string& target, const std::string& dependency) const;

    // 查找传递冗余依赖
    std::vector<std::string> FindTransitiveRedundantDependencies(const std::string& target) const;

    // 内部：查找两个节点之间的所有简单路径（用于影响分析）
    void FindAllSimplePaths(
        const std::string& from, const std::string& to,
        std::unordered_set<std::string>& visited,
        std::vector<std::string>& path,
        std::vector<std::vector<std::string>>& result,
        size_t max_paths) const;
};

#endif
