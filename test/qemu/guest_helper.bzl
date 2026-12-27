# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A third-party program that a guest image carries (see unsanitized.bzl)."""

load("@rules_cc//cc:defs.bzl", "cc_binary")
load("@dircachefs//test/qemu:unsanitized.bzl", "unsanitized")

# A third-party program measures nothing of dcfs: under `bazel coverage` it is
# built as in the plain build, without counters (.bazelrc's coverage_build takes
# them from all third-party code) and so without the runtime that would write
# them. The runtime of a program with no counters prints an error, which
# run-qemu.sh reads as a lost profile.
_NO_COVERAGE = ["-coverage", "-llvm_coverage_map_format"]

def guest_helper_binary(name, **kwargs):
    """A cc_binary named `name` that a msan or tsan build leaves uninstrumented.

    The program itself is `<name>_plain`; `name` is the rule that carries its
    files through the configuration transition of unsanitized.bzl.

    Args:
      name: the label guests and images name.
      **kwargs: the cc_binary's attributes.
    """
    visibility = kwargs.pop("visibility", None)
    testonly = kwargs.get("testonly")
    features = kwargs.pop("features", []) + _NO_COVERAGE
    cc_binary(name = name + "_plain", features = features, **kwargs)
    unsanitized(
        name = name,
        files = ":" + name + "_plain",
        testonly = testonly,
        visibility = visibility,
    )
