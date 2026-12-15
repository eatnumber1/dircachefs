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

_DAEMONS = [
    "main_static",
    "main_static_checked",
    "main_static_hold",
    "main_static_traced",
]

_ImageSrcsInfo = provider(
    doc = "The labels of an image's srcs, and which are guest_daemon wrappers.",
    fields = {
        "raw_daemons": "srcs that are a //dcfs daemon binary taken directly",
        "wrapped": "srcs that carry GuestDaemonInfo",
    },
)

def _image_srcs_impl(_target, ctx):
    srcs = getattr(ctx.rule.attr, "srcs", [])
    return [_ImageSrcsInfo(
        raw_daemons = [
            str(s.label)
            for s in srcs
            if s.label.package == "dcfs" and s.label.name in _DAEMONS
        ],
        wrapped = [str(s.label) for s in srcs if GuestDaemonInfo in s],
    )]

_image_srcs = aspect(implementation = _image_srcs_impl)

def _image_impl(ctx):
    env = analysistest.begin(ctx)
    info = analysistest.target_under_test(env)[_ImageSrcsInfo]
    asserts.equals(
        env,
        [],
        info.raw_daemons,
        "the image takes a daemon unwrapped (wrap it in guest_daemon)",
    )
    asserts.true(
        env,
        len(info.wrapped) > 0,
        "the image takes no guest_daemon",
    )
    return analysistest.end(env)

# A guest image takes its daemon through guest_daemon, never a //dcfs
# daemon binary directly (which would boot the -O0 build).
guest_image_daemon_test = analysistest.make(
    _image_impl,
    extra_target_under_test_aspects = [_image_srcs],
)
