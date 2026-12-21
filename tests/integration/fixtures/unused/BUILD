cc_library(
    name = "used",
    hdrs = ["used.h"],
)

cc_library(
    name = "orphan",
    hdrs = ["orphan.h"],
)

cc_library(
    name = "consumer",
    srcs = ["consumer.cc"],
    deps = [
        ":orphan",
        ":used",
    ],
)
