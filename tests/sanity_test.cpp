#include <gtest/gtest.h>

// Basic sanity check: the test framework is working
TEST(Sanity, FrameworkLoads) {
    EXPECT_TRUE(true);
    EXPECT_EQ(1 + 1, 2);
}

TEST(Sanity, StlContainers) {
    std::vector<int> v{1, 2, 3};
    EXPECT_EQ(v.size(), 3u);
    EXPECT_FALSE(v.empty());

    std::unordered_map<std::string, int> m;
    m["foo"] = 42;
    EXPECT_EQ(m["foo"], 42);
    EXPECT_EQ(m.count("bar"), 0u);
}
