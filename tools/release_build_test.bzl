# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Analysis test of release_binary: what the released dcfs is built with.

Nothing else notices if the release loses LTO, its profile, `-c opt` or the
register of the frame pointer: it still works, and is slower.
"""

load("@bazel_skylib//lib:unittest.bzl", "analysistest", "asserts")
load(":release_build.bzl", "ReleaseBuildInfo")

def _release_build_impl(ctx):
    env = analysistest.begin(ctx)
    info = analysistest.target_under_test(env)[ReleaseBuildInfo]
    asserts.true(env, info.compiles, "the binary compiles no source")
    for argv in info.compiles:
        for flag in ["-flto=thin", "-DNDEBUG", "-fomit-frame-pointer"]:
            asserts.true(env, flag in argv, "%s missing from %s" % (flag, argv))
        asserts.true(
            env,
            [a for a in argv if a.startswith("-fprofile-use=")],
            "no profile in %s" % argv,
        )
    asserts.true(
        env,
        "-flto=thin" in info.linkopts,
        "-flto=thin missing from the link: %s" % info.linkopts,
    )
    return analysistest.end(env)

release_build_test = analysistest.make(_release_build_impl)
