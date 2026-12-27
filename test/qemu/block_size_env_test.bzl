# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Analysis regression: block_size reaches the guest's run-qemu.sh.

qemu_test and qemu_cc_test give the sh_test the env entry DCFS_BLOCK_SIZE
that scripts/run-qemu.sh turns into the virtio-blk disks' block size. The
native btrfs xfstests shards are manual and no presubmit runs them, so this is
the check that fails when the wiring goes. Same shape as memory_test.bzl.
"""

load("@bazel_skylib//lib:unittest.bzl", "analysistest", "asserts")

_Guest = provider(fields = ["env"])

def _guest_impl(target, ctx):
    return [_Guest(env = ctx.rule.attr.env)]

_guest = aspect(implementation = _guest_impl)

def _impl(ctx):
    env = analysistest.begin(ctx)
    guest = analysistest.target_under_test(env)[_Guest]
    asserts.equals(
        env,
        ctx.attr.block_size,
        guest.env.get("DCFS_BLOCK_SIZE", ""),
    )
    return analysistest.end(env)

_block_size_env_test = analysistest.make(
    _impl,
    attrs = {"block_size": attr.string()},
    extra_target_under_test_aspects = [_guest],
)

def block_size_env_test(name, target, block_size):
    """Pins DCFS_BLOCK_SIZE in `target`'s env: "" for a target with none."""
    _block_size_env_test(
        name = name,
        size = "small",
        timeout = "short",
        target_under_test = target,
        block_size = block_size,
    )
