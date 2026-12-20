# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""A third-party program that a guest image carries (see unsanitized.bzl)."""

load("@rules_cc//cc:defs.bzl", "cc_binary")
load("@dircachefs//test/qemu:unsanitized.bzl", "unsanitized")

def guest_helper_binary(name, **kwargs):
    """A cc_binary named `name` that --config=msan builds uninstrumented.

    The program itself is `<name>_plain`; `name` is the rule that carries its
    files through the configuration transition of unsanitized.bzl.

    Args:
      name: the label guests and images name.
      **kwargs: the cc_binary's attributes.
    """
    visibility = kwargs.pop("visibility", None)
    testonly = kwargs.get("testonly")
    cc_binary(name = name + "_plain", **kwargs)
    unsanitized(
        name = name,
        files = ":" + name + "_plain",
        testonly = testonly,
        visibility = visibility,
    )
