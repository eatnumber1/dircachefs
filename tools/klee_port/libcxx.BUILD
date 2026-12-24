# EXPERIMENT (klee-llvm22): libc++ of llvm-project 22.1.8 as bitcode, the
# definition of lane 113's `c++_proof` (third_party/libcxx_msan/llvm_raw.BUILD
# on branch parser-proof-third-party). The same source archive as @llvm-raw,
# in a repository of its own so that nothing shared changes.
load("@rules_cc//cc:defs.bzl", "cc_library")

cc_library(
    name = "c++_proof",
    srcs = glob(
        [
            "libcxx/src/*.cpp",
            "libcxx/src/filesystem/*.cpp",
            "libcxx/src/ryu/*.cpp",
            "libcxx/src/**/*.h",
            "libcxx/src/**/*.ipp",
            "libcxx/src/**/*.inc",
        ],
        exclude = [
            "libcxx/src/support/win32/**",
            "libcxx/src/support/solaris/**",
            "libcxx/src/support/ibm/**",
            "libcxx/src/pstl/**",
        ],
        allow_empty = True,
    ),
    copts = [
        "-w",
        "-fvisibility-inlines-hidden",
        "-std=c++23",
        "-D_LIBCPP_BUILDING_LIBRARY",
        "-DLIBCXX_BUILDING_LIBCXXABI",
    ],
    includes = [
        "libc",
        "libcxx/src",
        "libcxxabi/include",
        "libunwind/include",
    ],
    textual_hdrs = glob(
        [
            "libc/shared/**",
            "libc/src/__support/**",
            "libc/hdr/**",
            "libc/include/**",
            "libc/src/string/**",
        ],
        allow_empty = True,
    ),
    alwayslink = True,
    visibility = ["//visibility:public"],
)
