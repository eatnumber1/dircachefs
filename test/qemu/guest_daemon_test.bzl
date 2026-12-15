# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Analysis tests of guest_daemon: what the guest's dcfs is built with.

Nothing else notices if the daemon the initramfs takes drops back to -O0,
or gains -DNDEBUG (which would turn off the asserts the guests check).
"""

load("@bazel_skylib//lib:unittest.bzl", "analysistest", "asserts")
load(":guest_daemon.bzl", "GuestDaemonInfo", "OPTIMIZE_FLAG")

def _optimized_impl(ctx):
    env = analysistest.begin(ctx)
    copts = analysistest.target_under_test(env)[GuestDaemonInfo].copts
    asserts.true(
        env,
        OPTIMIZE_FLAG in copts,
        "%s missing from %s" % (OPTIMIZE_FLAG, copts),
    )
    asserts.false(
        env,
        "-DNDEBUG" in copts,
        "-DNDEBUG on the guest daemon: %s" % copts,
    )
    return analysistest.end(env)

guest_daemon_optimized_test = analysistest.make(_optimized_impl)

def _untransitioned_impl(ctx):
    env = analysistest.begin(ctx)
    copts = analysistest.target_under_test(env)[GuestDaemonInfo].copts
    asserts.false(
        env,
        OPTIMIZE_FLAG in copts,
        "%s added under a sanitizer or coverage: %s" % (OPTIMIZE_FLAG, copts),
    )
    return analysistest.end(env)

guest_daemon_untransitioned_test = analysistest.make(
    _untransitioned_impl,
    # A transition cannot set --define, so coverage stands for the configs
    # that keep their own flags (their select()s are alike).
    config_settings = {"//command_line_option:collect_code_coverage": True},
)
