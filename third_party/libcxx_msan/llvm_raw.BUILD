# The root package of @llvm-raw (llvm-project 23.1.8 source). The overlay
# under utils/bazel is a separate package; nothing else is a package here.
load("@rules_cc//cc:defs.bzl", "cc_library")

# The licence texts of the LLVM runtimes the shipped binary links, for the
# release's notices (tools/release/licences.bzl).
exports_files([
    "LICENSE.TXT",
    "compiler-rt/LICENSE.TXT",
    "libcxx/LICENSE.TXT",
    "libcxxabi/LICENSE.TXT",
    "libunwind/LICENSE.TXT",
])

# Compiled against the toolchain's own libc++ headers (the release's, same
# version and __config_site as the code it will link with), not libcxx/include.
_COMMON = [
    "-fsanitize=memory",
    "-fsanitize-memory-track-origins=2",
    "-fno-omit-frame-pointer",
    "-g",
    "-O1",
    "-funwind-tables",
    "-fvisibility-inlines-hidden",
    "-w",
]

cc_library(
    name = "c++_msan",
    srcs = glob(
        [
            "libcxx/src/*.cpp",
            "libcxx/src/filesystem/*.cpp",
            "libcxx/src/ryu/*.cpp",
            "libcxx/src/**/*.h",
            "libcxx/src/**/*.ipp",
            "libcxx/src/**/*.inc",
        ],
        allow_empty = True,
        exclude = [
            "libcxx/src/support/win32/**",
            "libcxx/src/support/solaris/**",
            "libcxx/src/support/ibm/**",
            "libcxx/src/pstl/**",
        ],
    ),
    # C++26, as libcxx/CMakeLists.txt builds it (text_encoding.cpp needs it).
    copts = _COMMON + [
        "-std=c++26",
        "-D_LIBCPP_BUILDING_LIBRARY",
        "-DLIBCXX_BUILDING_LIBCXXABI",
    ],
    includes = [
        "libc",
        "libcxx/src",
        "libcxxabi/include",
        "libunwind/include",
    ],
    # Their own -fsanitize=memory would meet another build's sanitizer flags.
    target_compatible_with = select({
        "@bedrock//tools/build_settings:msan_build": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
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
    visibility = ["//visibility:public"],
    alwayslink = True,
)

cc_library(
    name = "c++abi_msan",
    srcs = glob(
        [
            "libcxxabi/src/*.cpp",
            "libcxxabi/src/*.h",
            "libcxxabi/src/demangle/*.h",
            "libcxxabi/include/*.h",
            "libunwind/include/*.h",
            "libunwind/include/mach-o/*",
        ],
        allow_empty = True,
        exclude = [
            "libcxxabi/src/cxa_noexception.cpp",
        ],
    ),
    copts = _COMMON + [
        "-std=c++23",
        "-D_LIBCXXABI_BUILDING_LIBRARY",
        "-D_LIBCPP_ENABLE_CXX17_REMOVED_UNEXPECTED_FUNCTIONS",
        "-fexceptions",
        "-DLIBCXXABI_USE_LLVM_UNWINDER",
    ],
    includes = [
        "libcxx/src",
        "libcxxabi/include",
        "libcxxabi/src",
        "libunwind/include",
    ],
    # Their own -fsanitize=memory would meet another build's sanitizer flags.
    target_compatible_with = select({
        "@bedrock//tools/build_settings:msan_build": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    textual_hdrs = glob([
        "libcxxabi/src/demangle/*.def",
        "libcxx/src/include/**",
    ]),
    visibility = ["//visibility:public"],
    alwayslink = True,
)

# EXPERIMENT (parser-proof-third-party): libc++ as bitcode for crux-llvm.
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
        allow_empty = True,
        exclude = [
            "libcxx/src/support/win32/**",
            "libcxx/src/support/solaris/**",
            "libcxx/src/support/ibm/**",
            "libcxx/src/pstl/**",
        ],
    ),
    copts = [
        "-w",
        "-fvisibility-inlines-hidden",
    ] + [
        "-std=c++26",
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
    visibility = ["//visibility:public"],
    alwayslink = True,
)
