#include <gtest/gtest.h>
#include "graph/DependencyGraph.h"
#include "struct.h"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

namespace {

// Convenience builder for BazelTarget with only the fields the graph cares
// about (name, deps).
BazelTarget MakeTarget(const std::string& name,
                       std::vector<std::string> deps = {}) {
    BazelTarget t;
    t.name = name;
    t.full_label = "//pkg:" + name;
    t.deps = std::move(deps);
    return t;
}

// Build a DependencyGraph from an initializer list of (name, deps) pairs.
DependencyGraph MakeGraph(
    std::initializer_list<std::pair<std::string, std::vector<std::string>>>
        entries) {
    std::unordered_map<std::string, BazelTarget> targets;
    for (auto& e : entries) {
        targets.emplace(e.first, MakeTarget(e.first, e.second));
    }
    return DependencyGraph(targets);
}

// Return true when a sorted cycles list contains a specific cycle (order
// independent within each cycle, since canonicalization may reorder).
bool CycleContains(const std::vector<std::vector<std::string>>& cycles,
                   const std::vector<std::string>& expected) {
    std::unordered_set<std::string> expected_set(expected.begin(),
                                                  expected.end());
    for (const auto& c : cycles) {
        if (c.size() != expected.size()) continue;
        std::unordered_set<std::string> actual(c.begin(), c.end());
        if (actual == expected_set) return true;
    }
    return false;
}

// Count how many cycles contain at least all the nodes in `expected`.
size_t CountCyclesContaining(
    const std::vector<std::vector<std::string>>& cycles,
    const std::vector<std::string>& expected) {
    std::unordered_set<std::string> expected_set(expected.begin(),
                                                  expected.end());
    size_t count = 0;
    for (const auto& c : cycles) {
        std::unordered_set<std::string> actual(c.begin(), c.end());
        if (actual == expected_set) ++count;
    }
    return count;
}

}  // namespace

// ===========================================================================
// Test Suite: EmptyGraph
// ===========================================================================

TEST(EmptyGraph, NoTargets_NoCycles) {
    std::unordered_map<std::string, BazelTarget> empty;
    DependencyGraph g(empty);
    EXPECT_TRUE(g.FindCycles().empty());
}

TEST(EmptyGraph, NoTargets_GetDirectDependencies_ReturnsEmpty) {
    std::unordered_map<std::string, BazelTarget> empty;
    DependencyGraph g(empty);
    const auto& deps = g.GetDirectDependencies("nonexistent");
    EXPECT_TRUE(deps.empty());
}

TEST(EmptyGraph, NoTargets_GetTransitiveDependencies_ReturnsEmpty) {
    std::unordered_map<std::string, BazelTarget> empty;
    DependencyGraph g(empty);
    const auto& trans = g.GetTransitiveDependencies("nonexistent");
    EXPECT_TRUE(trans.empty());
}

TEST(EmptyGraph, NoTargets_HasDirectEdge_ReturnsFalse) {
    std::unordered_map<std::string, BazelTarget> empty;
    DependencyGraph g(empty);
    EXPECT_FALSE(g.HasDirectEdge("A", "B"));
}

TEST(EmptyGraph, NoTargets_HasTransitiveDependency_ReturnsFalse) {
    std::unordered_map<std::string, BazelTarget> empty;
    DependencyGraph g(empty);
    EXPECT_FALSE(g.HasTransitiveDependency("A", "B"));
}

TEST(EmptyGraph, NoTargets_GetReverseDependencies_ReturnsEmpty) {
    std::unordered_map<std::string, BazelTarget> empty;
    DependencyGraph g(empty);
    const auto& rev = g.GetReverseDependencies("nonexistent");
    EXPECT_TRUE(rev.empty());
}

TEST(EmptyGraph, NoTargets_FindUnusedDependencies_ReturnsEmpty) {
    std::unordered_map<std::string, BazelTarget> empty;
    DependencyGraph g(empty);
    EXPECT_TRUE(g.FindUnusedDependencies("nonexistent").empty());
}

TEST(EmptyGraph, NoTargets_FindAllUnusedDependencies_ReturnsEmpty) {
    std::unordered_map<std::string, BazelTarget> empty;
    DependencyGraph g(empty);
    EXPECT_TRUE(g.FindAllUnusedDependencies().empty());
}

// ===========================================================================
// Test Suite: SingleTarget
// ===========================================================================

TEST(SingleTarget, NoDeps_NoCycles) {
    auto g = MakeGraph({{"A", {}}});
    EXPECT_TRUE(g.FindCycles().empty());
}

TEST(SingleTarget, NoDeps_TransitiveDepsEmpty) {
    auto g = MakeGraph({{"A", {}}});
    const auto& trans = g.GetTransitiveDependencies("A");
    EXPECT_TRUE(trans.empty());
}

TEST(SingleTarget, NoDeps_DirectDepsEmpty) {
    auto g = MakeGraph({{"A", {}}});
    const auto& deps = g.GetDirectDependencies("A");
    EXPECT_TRUE(deps.empty());
}

TEST(SingleTarget, NoDeps_NoReverseDeps) {
    auto g = MakeGraph({{"A", {}}});
    const auto& rev = g.GetReverseDependencies("A");
    EXPECT_TRUE(rev.empty());
}

// ===========================================================================
// Test Suite: LinearChain
// ===========================================================================

TEST(LinearChain, ThreeNodes_NoCycles) {
    // A -> B -> C
    auto g = MakeGraph({{"A", {"B"}}, {"B", {"C"}}, {"C", {}}});
    EXPECT_TRUE(g.FindCycles().empty());
}

TEST(LinearChain, HasDirectEdge) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {"C"}}, {"C", {}}});
    EXPECT_TRUE(g.HasDirectEdge("A", "B"));
    EXPECT_TRUE(g.HasDirectEdge("B", "C"));
    EXPECT_FALSE(g.HasDirectEdge("A", "C"));
    EXPECT_FALSE(g.HasDirectEdge("C", "A"));
}

TEST(LinearChain, HasTransitiveDependency) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {"C"}}, {"C", {}}});
    EXPECT_TRUE(g.HasTransitiveDependency("A", "B"));
    EXPECT_TRUE(g.HasTransitiveDependency("A", "C"));
    EXPECT_TRUE(g.HasTransitiveDependency("B", "C"));
    EXPECT_FALSE(g.HasTransitiveDependency("B", "A"));
    EXPECT_FALSE(g.HasTransitiveDependency("C", "A"));
}

TEST(LinearChain, GetTransitiveDependencies_ASeesBAndC) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {"C"}}, {"C", {}}});
    const auto& trans = g.GetTransitiveDependencies("A");
    EXPECT_EQ(trans.size(), 2u);
    EXPECT_TRUE(trans.count("B"));
    EXPECT_TRUE(trans.count("C"));
}

TEST(LinearChain, GetTransitiveDependencies_BSeesOnlyC) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {"C"}}, {"C", {}}});
    const auto& trans = g.GetTransitiveDependencies("B");
    EXPECT_EQ(trans.size(), 1u);
    EXPECT_TRUE(trans.count("C"));
}

TEST(LinearChain, GetTransitiveDependencies_CSeesNone) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {"C"}}, {"C", {}}});
    const auto& trans = g.GetTransitiveDependencies("C");
    EXPECT_TRUE(trans.empty());
}

TEST(LinearChain, GetDirectDependencies) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {"C"}}, {"C", {}}});
    EXPECT_EQ(g.GetDirectDependencies("A").size(), 1u);
    EXPECT_EQ(g.GetDirectDependencies("B").size(), 1u);
    EXPECT_TRUE(g.GetDirectDependencies("C").empty());
}

TEST(LinearChain, GetReverseDependencies) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {"C"}}, {"C", {}}});
    const auto& rev_b = g.GetReverseDependencies("B");
    EXPECT_EQ(rev_b.size(), 1u);
    EXPECT_TRUE(rev_b.count("A"));

    const auto& rev_c = g.GetReverseDependencies("C");
    EXPECT_EQ(rev_c.size(), 1u);
    EXPECT_TRUE(rev_c.count("B"));

    const auto& rev_a = g.GetReverseDependencies("A");
    EXPECT_TRUE(rev_a.empty());
}

// ===========================================================================
// Test Suite: TwoNodeCycle
// ===========================================================================

TEST(TwoNodeCycle, DetectsCycle) {
    // A <-> B
    auto g = MakeGraph({{"A", {"B"}}, {"B", {"A"}}});
    auto cycles = g.FindCycles();
    ASSERT_EQ(cycles.size(), 1u);
    EXPECT_TRUE(CycleContains(cycles, {"A", "B"}));
}

TEST(TwoNodeCycle, BothDirectionsDirectEdge) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {"A"}}});
    EXPECT_TRUE(g.HasDirectEdge("A", "B"));
    EXPECT_TRUE(g.HasDirectEdge("B", "A"));
}

TEST(TwoNodeCycle, MutualTransitiveDependency) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {"A"}}});
    EXPECT_TRUE(g.HasTransitiveDependency("A", "B"));
    EXPECT_TRUE(g.HasTransitiveDependency("B", "A"));
}

TEST(TwoNodeCycle, GetTransitiveDependencies_EachSeesOther) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {"A"}}});
    const auto& trans_a = g.GetTransitiveDependencies("A");
    EXPECT_TRUE(trans_a.count("B"));
    const auto& trans_b = g.GetTransitiveDependencies("B");
    EXPECT_TRUE(trans_b.count("A"));
}

// ===========================================================================
// Test Suite: SelfLoop
// ===========================================================================

TEST(SelfLoop, DetectsSelfLoop) {
    // A -> A
    auto g = MakeGraph({{"A", {"A"}}});
    auto cycles = g.FindCycles();
    ASSERT_EQ(cycles.size(), 1u);
    ASSERT_EQ(cycles[0].size(), 1u);
    EXPECT_EQ(cycles[0][0], "A");
}

TEST(SelfLoop, HasDirectEdgeSelf) {
    auto g = MakeGraph({{"A", {"A"}}});
    EXPECT_TRUE(g.HasDirectEdge("A", "A"));
}

TEST(SelfLoop, HasTransitiveDependencySelf) {
    auto g = MakeGraph({{"A", {"A"}}});
    EXPECT_TRUE(g.HasTransitiveDependency("A", "A"));
}

// ===========================================================================
// Test Suite: ThreeNodeCycle
// ===========================================================================

TEST(ThreeNodeCycle, DetectsCycle) {
    // A -> B -> C -> A
    auto g = MakeGraph({{"A", {"B"}}, {"B", {"C"}}, {"C", {"A"}}});
    auto cycles = g.FindCycles();
    ASSERT_EQ(cycles.size(), 1u);
    EXPECT_TRUE(CycleContains(cycles, {"A", "B", "C"}));
}

TEST(ThreeNodeCycle, AllDirectEdges) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {"C"}}, {"C", {"A"}}});
    EXPECT_TRUE(g.HasDirectEdge("A", "B"));
    EXPECT_TRUE(g.HasDirectEdge("B", "C"));
    EXPECT_TRUE(g.HasDirectEdge("C", "A"));
    EXPECT_FALSE(g.HasDirectEdge("A", "C"));
    EXPECT_FALSE(g.HasDirectEdge("B", "A"));
    EXPECT_FALSE(g.HasDirectEdge("C", "B"));
}

TEST(ThreeNodeCycle, AllNodesAreMutuallyTransitive) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {"C"}}, {"C", {"A"}}});
    EXPECT_TRUE(g.HasTransitiveDependency("A", "B"));
    EXPECT_TRUE(g.HasTransitiveDependency("A", "C"));
    EXPECT_TRUE(g.HasTransitiveDependency("B", "A"));
    EXPECT_TRUE(g.HasTransitiveDependency("B", "C"));
    EXPECT_TRUE(g.HasTransitiveDependency("C", "A"));
    EXPECT_TRUE(g.HasTransitiveDependency("C", "B"));
}

// ===========================================================================
// Test Suite: Diamond
// ===========================================================================

TEST(Diamond, NoCycles) {
    // A -> B, A -> C, B -> D, C -> D
    auto g = MakeGraph({
        {"A", {"B", "C"}},
        {"B", {"D"}},
        {"C", {"D"}},
        {"D", {}},
    });
    EXPECT_TRUE(g.FindCycles().empty());
}

TEST(Diamond, HasDirectEdges) {
    auto g = MakeGraph({
        {"A", {"B", "C"}},
        {"B", {"D"}},
        {"C", {"D"}},
        {"D", {}},
    });
    EXPECT_TRUE(g.HasDirectEdge("A", "B"));
    EXPECT_TRUE(g.HasDirectEdge("A", "C"));
    EXPECT_TRUE(g.HasDirectEdge("B", "D"));
    EXPECT_TRUE(g.HasDirectEdge("C", "D"));
    EXPECT_FALSE(g.HasDirectEdge("A", "D"));
    EXPECT_FALSE(g.HasDirectEdge("B", "C"));
}

TEST(Diamond, TransitiveDependencies) {
    auto g = MakeGraph({
        {"A", {"B", "C"}},
        {"B", {"D"}},
        {"C", {"D"}},
        {"D", {}},
    });
    // A sees B, C, D transitively
    const auto& trans_a = g.GetTransitiveDependencies("A");
    EXPECT_EQ(trans_a.size(), 3u);
    EXPECT_TRUE(trans_a.count("B"));
    EXPECT_TRUE(trans_a.count("C"));
    EXPECT_TRUE(trans_a.count("D"));

    // B sees D
    const auto& trans_b = g.GetTransitiveDependencies("B");
    EXPECT_EQ(trans_b.size(), 1u);
    EXPECT_TRUE(trans_b.count("D"));

    // C sees D
    const auto& trans_c = g.GetTransitiveDependencies("C");
    EXPECT_EQ(trans_c.size(), 1u);
    EXPECT_TRUE(trans_c.count("D"));

    // D sees nothing
    EXPECT_TRUE(g.GetTransitiveDependencies("D").empty());
}

TEST(Diamond, HasTransitiveDependency_AtoD) {
    auto g = MakeGraph({
        {"A", {"B", "C"}},
        {"B", {"D"}},
        {"C", {"D"}},
        {"D", {}},
    });
    EXPECT_TRUE(g.HasTransitiveDependency("A", "D"));
    EXPECT_TRUE(g.HasTransitiveDependency("B", "D"));
    EXPECT_TRUE(g.HasTransitiveDependency("C", "D"));
    EXPECT_FALSE(g.HasTransitiveDependency("D", "A"));
}

TEST(Diamond, ReverseDependencies) {
    auto g = MakeGraph({
        {"A", {"B", "C"}},
        {"B", {"D"}},
        {"C", {"D"}},
        {"D", {}},
    });
    // D is depended on by both B and C
    const auto& rev_d = g.GetReverseDependencies("D");
    EXPECT_EQ(rev_d.size(), 2u);
    EXPECT_TRUE(rev_d.count("B"));
    EXPECT_TRUE(rev_d.count("C"));

    // B is depended on by A
    const auto& rev_b = g.GetReverseDependencies("B");
    EXPECT_EQ(rev_b.size(), 1u);
    EXPECT_TRUE(rev_b.count("A"));

    // C is depended on by A
    const auto& rev_c = g.GetReverseDependencies("C");
    EXPECT_EQ(rev_c.size(), 1u);
    EXPECT_TRUE(rev_c.count("A"));

    // A has no reverse deps
    EXPECT_TRUE(g.GetReverseDependencies("A").empty());
}

// ===========================================================================
// Test Suite: MultipleCycles
// ===========================================================================

TEST(MultipleCycles, TwoSeparateCycles) {
    // Cycle 1: A <-> B
    // Cycle 2: C <-> D
    auto g = MakeGraph({
        {"A", {"B"}},
        {"B", {"A"}},
        {"C", {"D"}},
        {"D", {"C"}},
    });
    auto cycles = g.FindCycles();
    EXPECT_EQ(cycles.size(), 2u);
    EXPECT_TRUE(CycleContains(cycles, {"A", "B"}));
    EXPECT_TRUE(CycleContains(cycles, {"C", "D"}));
}

TEST(MultipleCycles, OverlappingCycles) {
    // A -> B -> A  (cycle 1)
    // A -> C -> A  (cycle 2)
    // Three-node cycle A -> B -> C -> A
    auto g = MakeGraph({
        {"A", {"B", "C"}},
        {"B", {"A", "C"}},
        {"C", {"A"}},
    });
    auto cycles = g.FindCycles();
    // Should detect at least the A<->B and A<->C and A->B->C->A cycles
    EXPECT_GE(cycles.size(), 1u);
    // The three-node cycle A->B->C->A must be found
    EXPECT_TRUE(CycleContains(cycles, {"A", "B", "C"}));
}

TEST(MultipleCycles, MixedCycleAndAcyclic) {
    // A -> B -> C -> B  (cycle: B <-> C)
    // D -> E -> F (acyclic chain)
    auto g = MakeGraph({
        {"A", {"B"}},
        {"B", {"C"}},
        {"C", {"B"}},
        {"D", {"E"}},
        {"E", {"F"}},
        {"F", {}},
    });
    auto cycles = g.FindCycles();
    EXPECT_EQ(cycles.size(), 1u);
    EXPECT_TRUE(CycleContains(cycles, {"B", "C"}));
}

// ===========================================================================
// Test Suite: SelfLoopWithinMultiNodeCycle
// ===========================================================================

TEST(SelfLoopWithinMultiNodeCycle, TwoNodeCycleWithSelfLoop) {
    // A <-> B plus A -> A
    auto g = MakeGraph({
        {"A", {"B", "A"}},
        {"B", {"A"}},
    });
    auto cycles = g.FindCycles();
    ASSERT_EQ(cycles.size(), 2u);
    EXPECT_TRUE(CycleContains(cycles, {"A", "B"}));
    EXPECT_TRUE(CycleContains(cycles, {"A"}));

    // Check path lengths without depending on cycle ordering or node order
    // inside a cycle: the 2-cycle must have 2 unique nodes, the self-loop 1.
    size_t two_node_len = 0;
    size_t self_loop_len = 0;
    for (const auto& cycle : cycles) {
        std::unordered_set<std::string> nodes(cycle.begin(), cycle.end());
        if (nodes == std::unordered_set<std::string>({"A", "B"})) {
            two_node_len = cycle.size();
        } else if (nodes == std::unordered_set<std::string>({"A"})) {
            self_loop_len = cycle.size();
        }
    }
    EXPECT_EQ(two_node_len, 2u);
    EXPECT_EQ(self_loop_len, 1u);
}

TEST(SelfLoopWithinMultiNodeCycle, ThreeNodeCycleWithMemberSelfLoop) {
    // A -> B -> C -> A plus B -> B
    auto g = MakeGraph({
        {"A", {"B"}},
        {"B", {"C", "B"}},
        {"C", {"A"}},
    });
    auto cycles = g.FindCycles();
    ASSERT_EQ(cycles.size(), 2u);
    EXPECT_TRUE(CycleContains(cycles, {"A", "B", "C"}));
    EXPECT_TRUE(CycleContains(cycles, {"B"}));

    // The 3-cycle must have 3 unique nodes (no duplicated start), the
    // self-loop exactly 1 node.
    size_t three_node_len = 0;
    size_t self_loop_len = 0;
    for (const auto& cycle : cycles) {
        std::unordered_set<std::string> nodes(cycle.begin(), cycle.end());
        if (nodes == std::unordered_set<std::string>({"A", "B", "C"})) {
            three_node_len = cycle.size();
        } else if (nodes == std::unordered_set<std::string>({"B"})) {
            self_loop_len = cycle.size();
        }
    }
    EXPECT_EQ(three_node_len, 3u);
    EXPECT_EQ(self_loop_len, 1u);
}

// ===========================================================================
// Test Suite: HasDirectEdge
// ===========================================================================

TEST(HasDirectEdge, NonexistentNode_ReturnsFalse) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {}}});
    EXPECT_FALSE(g.HasDirectEdge("Z", "A"));
    EXPECT_FALSE(g.HasDirectEdge("A", "Z"));
}

TEST(HasDirectEdge, ReverseOfActualEdge_ReturnsFalse) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {}}});
    EXPECT_TRUE(g.HasDirectEdge("A", "B"));
    EXPECT_FALSE(g.HasDirectEdge("B", "A"));
}

// ===========================================================================
// Test Suite: HasTransitiveDependency
// ===========================================================================

TEST(HasTransitiveDependency, DirectDep_ReturnsTrue) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {}}});
    EXPECT_TRUE(g.HasTransitiveDependency("A", "B"));
}

TEST(HasTransitiveDependency, NonexistentNode_ReturnsFalse) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {}}});
    EXPECT_FALSE(g.HasTransitiveDependency("Z", "A"));
    EXPECT_FALSE(g.HasTransitiveDependency("A", "Z"));
}

TEST(HasTransitiveDependency, LongerChain) {
    // A -> B -> C -> D
    auto g = MakeGraph({
        {"A", {"B"}},
        {"B", {"C"}},
        {"C", {"D"}},
        {"D", {}},
    });
    EXPECT_TRUE(g.HasTransitiveDependency("A", "D"));
    EXPECT_TRUE(g.HasTransitiveDependency("A", "C"));
    EXPECT_TRUE(g.HasTransitiveDependency("B", "D"));
    EXPECT_FALSE(g.HasTransitiveDependency("D", "A"));
    EXPECT_FALSE(g.HasTransitiveDependency("C", "A"));
}

// ===========================================================================
// Test Suite: GetDirectDependencies
// ===========================================================================

TEST(GetDirectDependencies, ReturnsCorrectDeps) {
    auto g = MakeGraph({{"A", {"B", "C", "D"}}, {"B", {}}, {"C", {}}, {"D", {}}});
    const auto& deps = g.GetDirectDependencies("A");
    EXPECT_EQ(deps.size(), 3u);
    // Verify all three deps are present (order may vary due to sorting)
    std::unordered_set<std::string> dep_set(deps.begin(), deps.end());
    EXPECT_TRUE(dep_set.count("B"));
    EXPECT_TRUE(dep_set.count("C"));
    EXPECT_TRUE(dep_set.count("D"));
}

TEST(GetDirectDependencies, NonexistentTarget_ReturnsEmpty) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {}}});
    EXPECT_TRUE(g.GetDirectDependencies("Z").empty());
}

TEST(GetDirectDependencies, MultipleTargets) {
    auto g = MakeGraph({
        {"A", {"B", "C"}},
        {"B", {"C"}},
        {"C", {}},
    });
    EXPECT_EQ(g.GetDirectDependencies("A").size(), 2u);
    EXPECT_EQ(g.GetDirectDependencies("B").size(), 1u);
    EXPECT_TRUE(g.GetDirectDependencies("C").empty());
}

// ===========================================================================
// Test Suite: GetReverseDependencies
// ===========================================================================

TEST(GetReverseDependencies, MultipleDependers) {
    // A -> C, B -> C
    auto g = MakeGraph({{"A", {"C"}}, {"B", {"C"}}, {"C", {}}});
    const auto& rev_c = g.GetReverseDependencies("C");
    EXPECT_EQ(rev_c.size(), 2u);
    EXPECT_TRUE(rev_c.count("A"));
    EXPECT_TRUE(rev_c.count("B"));
}

TEST(GetReverseDependencies, NonexistentTarget_ReturnsEmpty) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {}}});
    EXPECT_TRUE(g.GetReverseDependencies("Z").empty());
}

TEST(GetReverseDependencies, TargetWithNoDependers) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {}}});
    EXPECT_TRUE(g.GetReverseDependencies("A").empty());
}

// ===========================================================================
// Test Suite: ExternalDependencies
// ===========================================================================

TEST(ExternalDependencies, AtSignDepsAreFiltered) {
    // A depends on B (internal) and @external//pkg:ext (external)
    auto g = MakeGraph({{"A", {"B", "@external//pkg:ext"}}, {"B", {}}});
    // External dep should be filtered out: A only has B as a direct dep
    const auto& deps = g.GetDirectDependencies("A");
    EXPECT_EQ(deps.size(), 1u);
    EXPECT_EQ(deps[0], "B");

    // No edge from A to @external
    EXPECT_FALSE(g.HasDirectEdge("A", "@external//pkg:ext"));
}

TEST(ExternalDependencies, AllExternal_NoEdges) {
    auto g = MakeGraph({{"A", {"@foo:bar", "@baz:qux"}}, {"B", {}}});
    const auto& deps = g.GetDirectDependencies("A");
    EXPECT_TRUE(deps.empty());
    EXPECT_TRUE(g.FindCycles().empty());
}

TEST(ExternalDependencies, MixedExternalAndInternal) {
    auto g = MakeGraph({
        {"A", {"@ext1:lib", "B", "@ext2:lib"}},
        {"B", {"C", "@ext3:lib"}},
        {"C", {}},
    });
    // A should only depend on B
    const auto& deps_a = g.GetDirectDependencies("A");
    EXPECT_EQ(deps_a.size(), 1u);

    // B should only depend on C
    const auto& deps_b = g.GetDirectDependencies("B");
    EXPECT_EQ(deps_b.size(), 1u);

    // Transitive deps: A should see B and C
    const auto& trans_a = g.GetTransitiveDependencies("A");
    EXPECT_TRUE(trans_a.count("B"));
    EXPECT_TRUE(trans_a.count("C"));
    EXPECT_EQ(trans_a.size(), 2u);
}

// ===========================================================================
// Test Suite: FindUnusedDependencies (without SourceAnalyzer)
// ===========================================================================

TEST(FindUnusedDependencies, DepNotUsedByAnyOtherTarget) {
    // A -> B, where B has no other depender
    auto g = MakeGraph({{"A", {"B"}}, {"B", {}}});
    auto unused = g.FindUnusedDependencies("A");
    // B is only used by A itself; without SourceAnalyzer, "used by others"
    // check means B is unused (no reverse dep other than A).
    EXPECT_EQ(unused.size(), 1u);
    EXPECT_EQ(unused[0], "B");
}

TEST(FindUnusedDependencies, DepUsedByOtherTarget_NotMarkedUnused) {
    // A -> B, C -> B. B is used by C (other than A).
    auto g = MakeGraph({{"A", {"B"}}, {"B", {}}, {"C", {"B"}}});
    auto unused = g.FindUnusedDependencies("A");
    // B is also depended on by C, so it is "used"
    EXPECT_TRUE(unused.empty());
}

TEST(FindUnusedDependencies, AllDepsUsedByOthers) {
    // A -> B, A -> C; and D -> B, E -> C
    auto g = MakeGraph({
        {"A", {"B", "C"}},
        {"B", {}},
        {"C", {}},
        {"D", {"B"}},
        {"E", {"C"}},
    });
    auto unused = g.FindUnusedDependencies("A");
    EXPECT_TRUE(unused.empty());
}

TEST(FindUnusedDependencies, MixedUsedAndUnused) {
    // A -> B, A -> C, A -> D
    // C -> B (B is used by someone other than A)
    // D has no other depender
    // So only D should be unused for A
    auto g = MakeGraph({
        {"A", {"B", "C", "D"}},
        {"B", {}},
        {"C", {"B"}},
        {"D", {}},
    });
    auto unused = g.FindUnusedDependencies("A");
    // B is used by C, so not unused.
    // C has no other depender besides A -> unused.
    // D has no other depender besides A -> unused.
    std::unordered_set<std::string> unused_set(unused.begin(), unused.end());
    EXPECT_FALSE(unused_set.count("B"));
    EXPECT_TRUE(unused_set.count("C"));
    EXPECT_TRUE(unused_set.count("D"));
}

TEST(FindUnusedDependencies, NonexistentTarget_ReturnsEmpty) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {}}});
    EXPECT_TRUE(g.FindUnusedDependencies("Z").empty());
}

// ===========================================================================
// Test Suite: FindAllUnusedDependencies
// ===========================================================================

TEST(FindAllUnusedDependencies, CollectsAcrossTargets) {
    // A -> B (B has no other depender -> unused for A)
    // C -> D (D has no other depender -> unused for C)
    auto g = MakeGraph({
        {"A", {"B"}},
        {"B", {}},
        {"C", {"D"}},
        {"D", {}},
    });
    auto all = g.FindAllUnusedDependencies();
    EXPECT_EQ(all.size(), 2u);

    // Verify from_target / to_target pairs
    std::unordered_set<std::string> pairs;
    for (const auto& r : all) {
        pairs.insert(r.from_target + "->" + r.to_target);
    }
    EXPECT_TRUE(pairs.count("A->B"));
    EXPECT_TRUE(pairs.count("C->D"));
}

TEST(FindAllUnusedDependencies, ConfidenceIsMediumWithoutAnalyzer) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {}}});
    auto all = g.FindAllUnusedDependencies();
    ASSERT_FALSE(all.empty());
    for (const auto& r : all) {
        EXPECT_EQ(r.confidence, ConfidenceLevel::MEDIUM);
    }
}

TEST(FindAllUnusedDependencies, ReasonFieldPopulated) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {}}});
    auto all = g.FindAllUnusedDependencies();
    ASSERT_FALSE(all.empty());
    for (const auto& r : all) {
        EXPECT_FALSE(r.reason.empty());
    }
}

TEST(FindAllUnusedDependencies, EmptyGraph) {
    std::unordered_map<std::string, BazelTarget> empty;
    DependencyGraph g(empty);
    EXPECT_TRUE(g.FindAllUnusedDependencies().empty());
}

// ===========================================================================
// Test Suite: SetSourceAnalyzer
// ===========================================================================

TEST(SetSourceAnalyzer, CanSetNull) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {}}});
    // Should not crash or change behavior when set to nullptr
    g.SetSourceAnalyzer(nullptr);
    auto unused = g.FindUnusedDependencies("A");
    EXPECT_FALSE(unused.empty());  // graph-level analysis still works
}

// ===========================================================================
// Test Suite: TransitiveDependencyCaching
// ===========================================================================

TEST(TransitiveDependencyCaching, RepeatedCallsReturnSameReference) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {"C"}}, {"C", {}}});
    const auto& ref1 = g.GetTransitiveDependencies("A");
    const auto& ref2 = g.GetTransitiveDependencies("A");
    // Both references should point to the same underlying set (cached)
    EXPECT_EQ(&ref1, &ref2);
}

TEST(TransitiveDependencyCaching, ReverseDepsCached) {
    auto g = MakeGraph({{"A", {"B"}}, {"B", {}}});
    const auto& ref1 = g.GetReverseDependencies("B");
    const auto& ref2 = g.GetReverseDependencies("B");
    EXPECT_EQ(&ref1, &ref2);
}

// ===========================================================================
// Test Suite: DisconnectedGraph
// ===========================================================================

TEST(DisconnectedGraph, TwoIsolatedNodes_NoCycles) {
    auto g = MakeGraph({{"A", {}}, {"B", {}}});
    EXPECT_TRUE(g.FindCycles().empty());
    EXPECT_TRUE(g.GetTransitiveDependencies("A").empty());
    EXPECT_TRUE(g.GetTransitiveDependencies("B").empty());
}

TEST(DisconnectedGraph, TwoIsolatedComponents) {
    // Component 1: A -> B
    // Component 2: C -> D
    auto g = MakeGraph({
        {"A", {"B"}},
        {"B", {}},
        {"C", {"D"}},
        {"D", {}},
    });
    EXPECT_TRUE(g.FindCycles().empty());

    EXPECT_FALSE(g.HasTransitiveDependency("A", "C"));
    EXPECT_FALSE(g.HasTransitiveDependency("C", "A"));

    const auto& trans_a = g.GetTransitiveDependencies("A");
    EXPECT_EQ(trans_a.size(), 1u);
    EXPECT_TRUE(trans_a.count("B"));
}

// ===========================================================================
// Test Suite: DuplicateDependencies
// ===========================================================================

TEST(DuplicateDependencies, DuplicateInDepList_Deduplicated) {
    // A depends on B twice (should be deduplicated by the graph)
    std::unordered_map<std::string, BazelTarget> targets;
    targets.emplace("A", MakeTarget("A", {"B", "B"}));
    targets.emplace("B", MakeTarget("B"));
    DependencyGraph g(targets);

    const auto& deps = g.GetDirectDependencies("A");
    // B should appear only once
    int b_count = 0;
    for (const auto& d : deps) {
        if (d == "B") ++b_count;
    }
    EXPECT_EQ(b_count, 1);
}

// ===========================================================================
// Test Suite: LargeChain (stress)
// ===========================================================================

TEST(LargeChain, LongLinearChain_NoCycles) {
    // Build a chain: T0 -> T1 -> T2 -> ... -> T99
    std::unordered_map<std::string, BazelTarget> targets;
    for (int i = 0; i < 100; ++i) {
        std::string name = "T" + std::to_string(i);
        std::vector<std::string> deps;
        if (i + 1 < 100) {
            deps.push_back("T" + std::to_string(i + 1));
        }
        targets.emplace(name, MakeTarget(name, deps));
    }
    DependencyGraph g(targets);

    EXPECT_TRUE(g.FindCycles().empty());

    // T0 should transitively depend on all T1..T99
    const auto& trans = g.GetTransitiveDependencies("T0");
    EXPECT_EQ(trans.size(), 99u);
    for (int i = 1; i < 100; ++i) {
        EXPECT_TRUE(trans.count("T" + std::to_string(i)));
    }

    // T99 has no transitive deps
    EXPECT_TRUE(g.GetTransitiveDependencies("T99").empty());
}

TEST(LargeChain, LongLinearChain_TransitiveFromEnd) {
    std::unordered_map<std::string, BazelTarget> targets;
    for (int i = 0; i < 50; ++i) {
        std::string name = "N" + std::to_string(i);
        std::vector<std::string> deps;
        if (i + 1 < 50) {
            deps.push_back("N" + std::to_string(i + 1));
        }
        targets.emplace(name, MakeTarget(name, deps));
    }
    DependencyGraph g(targets);

    // N10 should see N11..N49 (39 nodes)
    const auto& trans = g.GetTransitiveDependencies("N10");
    EXPECT_EQ(trans.size(), 39u);
    EXPECT_TRUE(g.HasTransitiveDependency("N10", "N49"));
    EXPECT_FALSE(g.HasTransitiveDependency("N10", "N9"));
}
