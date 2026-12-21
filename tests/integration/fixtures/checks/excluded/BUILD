cc_library(
    name = "excluded_used",
    hdrs = ["excluded_used.h"],
)

cc_library(
    name = "excluded_unused",
    hdrs = ["excluded_unused.h"],
)

cc_library(
    name = "excluded_consumer",
    srcs = ["excluded_consumer.cc"],
    deps = [
        ":excluded_unused",
        ":excluded_used",
    ],
)
