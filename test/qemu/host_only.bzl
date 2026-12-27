# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""HOST_ONLY_COMPATIBLE: for the tests that need neither root nor the guest.

A test that runs on the host and does not depend on how our code was built
(TLC, the man page and flag checks, the repository-shape and SBOM checks, the
pure shell and Python tests of the tooling) gives the same answer under every
configuration. Bazel nevertheless reruns it whenever the configuration's hash
changes, and a sanitizer or coverage build changes it: the TLC tests alone are
about 20 minutes per rerun. Marking them incompatible with those builds drops
them there (the plain tiers still run them: `bazel test --config=fast //...`
and the rest are unchanged). Step 6.4a.

A host cc_test that links our own C++ (a library of dcfs/, tools/ or
test/qemu/) is not that: its answer depends on how our code was built.
ASan and UBSan exist to find the memory errors and undefined behaviour the
plain build passes over, and `bazel coverage` records the coverage of that
code, which nothing else may cover (host cc_tests record LLVM coverage,
.bazelrc `coverage`). Such a test says HOST_ONLY_CC_COMPATIBLE instead: it
runs in every build. A host cc_test with no dependency of ours (only gtest,
Abseil and a script it runs) keeps HOST_ONLY_COMPATIBLE.

Not for a test that reads the build's own flags or binaries (the warning-flag
tests, the banned-symbols gate): they say which builds they are for.
"""

load("//test/qemu:labels.bzl", "own")

HOST_ONLY_COMPATIBLE = select({
    own("@bedrock//tools/build_settings:asan_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:coverage_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:ubsan_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:msan_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:tsan_build"): [own("@platforms//:incompatible")],
    "//conditions:default": [],
})

HOST_ONLY_CC_COMPATIBLE = []

# A host target that links Clang's libraries from source (//third_party/llvm:
# clang_analysis and :clang_tooling) and the tests of our code over them. The
# coverage build compiles Clang without instrumentation (llvm_library's
# transition, third_party/llvm/overlay.bzl), so it costs one build of Clang in
# that configuration and measures our code. ASan, UBSan and MSan would
# instrument every compilation, Clang's thousands of actions with them, so
# those builds skip these targets.
NOT_SANITIZER_COMPATIBLE = select({
    own("@bedrock//tools/build_settings:asan_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:ubsan_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:msan_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:tsan_build"): [own("@platforms//:incompatible")],
    "//conditions:default": [],
})

# A UML guest test that is the only way of its behaviour (a time-travel test:
# it has no QEMU target) contributes its coverage as a QEMU guest does (rows
# F1598, F1540; uml_runner's --cov-* flags), so it runs under `bazel coverage`
# but not in the sanitizer builds, which have their own UML targets
# (NOT_COVERAGE_COMPATIBLE) when they run a dcfs daemon (`sanitizers = True`).
# One that runs no dcfs has nothing for ASan or UBSan to find in the guest
# (dirty_pin_test, time_travel_mounted_*_test, the native pjdfstest shards: a
# test of the kernel, the disk model and the guest's clock), so it has none.
UML_COVERAGE_COMPATIBLE = select({
    own("@bedrock//tools/build_settings:asan_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:ubsan_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:msan_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:tsan_build"): [own("@platforms//:incompatible")],
    "//conditions:default": [],
})

# The same for a time-travel target that also runs in the sanitizer builds
# (`sanitizers = True`): in `bazel coverage`, but not in coverage with a
# sanitizer. Not in the msan build: MemorySanitizer's runtime stops at its own
# start in a UML guest (msan_thread.cpp CHECK AddrIsInStack), which the QEMU
# guests do not do. F4005 finds why and whether UML's stack can satisfy it. Nor
# in the tsan build, where nobody has tried one.
UML_SANITIZED_COVERAGE_COMPATIBLE = select({
    own("@bedrock//tools/build_settings:msan_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:tsan_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:coverage_asan_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:coverage_ubsan_build"): [own("@platforms//:incompatible")],
    "//conditions:default": [],
})

# The sanitizer UML targets (`sanitizers = True`) with a QEMU target: not in
# the coverage builds, nor the msan and tsan builds
# (UML_SANITIZED_COVERAGE_COMPATIBLE).
NOT_COVERAGE_COMPATIBLE = select({
    own("@bedrock//tools/build_settings:msan_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:tsan_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:coverage_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:coverage_asan_build"): [own("@platforms//:incompatible")],
    own("@bedrock//tools/build_settings:coverage_ubsan_build"): [own("@platforms//:incompatible")],
    "//conditions:default": [],
})

# A test that needs a signal's handler to run while the call it interrupts is
# still made. ThreadSanitizer runs a handler only once the thread next enters
# its runtime, so such a test hangs or fails in that build.
# kernel_facts_fuse_requests_test also starts a thread in the child of a program
# that had several, which ThreadSanitizer ends the program for.
HANDLER_AT_ONCE_COMPATIBLE = select({
    own("@bedrock//tools/build_settings:tsan_build"): [own("@platforms//:incompatible")],
    "//conditions:default": [],
})

# A test that takes so long under ThreadSanitizer that a limit twice its time
# would be an hour, for every build (guest_limits.bzl has one limit for all),
# or, as the exhaustive tests of the SQL, some 15 minutes in each target. Each
# runs, in one thread, code that other tests of that build run.
SHORT_OF_TSAN_COMPATIBLE = select({
    own("@bedrock//tools/build_settings:tsan_build"): [own("@platforms//:incompatible")],
    "//conditions:default": [],
})

# A guest test that runs in the plain build only: the kernel variants of
# kernel_variants.bzl, which boot another kernel to see what differs there. A
# sanitizer or coverage build finds what it finds in dcfs on the default
# kernel, so the variants are incompatible with all of them.
PLAIN_ONLY_COMPATIBLE = select({
    own("@bedrock//tools/build_settings:plain_build"): [],
    "//conditions:default": [own("@platforms//:incompatible")],
})
