# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""life_walk_log: the lifetime table's walk, as a log of nodeids' traces.

The walk (dcfs/testonly/lifetime_walk.h) drives dcfs/lifetime_table.h
through every state it reaches within its bounds and writes the DCFS-LIFE
lines the daemon's recorder would; a tla_trace_log_test validates them
against formal/LifetimeTrace.tla. The walk is a build action, so the log is
cached as any output is: it depends on nothing but the walk's sources, and
the walk is deterministic (//dcfs/testonly:lifetime_walk_test).
"""

def _life_walk_log_impl(ctx):
    out = ctx.actions.declare_file(ctx.label.name + ".log")
    args = ctx.actions.args()
    args.add(out)
    if ctx.attr.nodeid:
        args.add_all(["nodeid", str(ctx.attr.nodeid)])
    elif ctx.attr.shards:
        args.add_all(["shard", str(ctx.attr.shard), str(ctx.attr.shards)])
    ctx.actions.run(
        outputs = [out],
        executable = ctx.executable._walk,
        arguments = [args],
        mnemonic = "LifetimeWalk",
        progress_message = "Walking the lifetime table into %{output}",
    )
    return [DefaultInfo(files = depset([out]))]

life_walk_log = rule(
    implementation = _life_walk_log_impl,
    doc = "Writes the lifetime table's walk (WalkBothCaps) as <name>.log: " +
          "every trace, one shard of them, or one nodeid's.",
    attrs = {
        "nodeid": attr.int(doc = "Only this nodeid's trace (0: not one)."),
        "shard": attr.int(doc = "With shards: the traces whose nodeid is " +
                                "this modulo shards."),
        "shards": attr.int(doc = "The number of shards (0: no sharding)."),
        "_walk": attr.label(
            default = "//dcfs/testonly:lifetime_walk",
            executable = True,
            cfg = "exec",
        ),
    },
)
