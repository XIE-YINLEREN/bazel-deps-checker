cc_library(
    name = "used_test_dep",
    hdrs = ["used_test_dep.h"],
)

cc_library(
    name = "unused_test_dep",
    hdrs = ["unused_test_dep.h"],
)

cc_test(
    name = "probe_test",
    srcs = ["probe_test.cc"],
    deps = [
        ":unused_test_dep",
        ":used_test_dep",
    ],
)
