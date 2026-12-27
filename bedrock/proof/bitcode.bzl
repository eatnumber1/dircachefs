# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The bitcode of a library and what it needs, for crux-llvm.

`bitcode(dep, overrides)` builds `dep` and everything under it in a
configuration whose compile actions write LLVM bitcode in place of objects
(`-emit-llvm`, -O2, no jump tables, no SimplifyCFG speculation: the flags the
proofs are measured with; see
docs/plan/notes/parser-proof-third-party-2026-12-24.md),
then links their objects with llvm-link into one module, and over it the
objects of each of `overrides` (llvm-link --override), which replace what is
defined earlier. Nothing outside these targets is built with those flags.

With `only_needed` the module holds `dep`'s own objects, the overrides, and of
the rest only what those refer to, one reference after another (llvm-link
--only-needed): for a `dep` that reaches libraries crux-llvm cannot read
(SQLite's tables of relative addresses), which its functions do not call. The
objects of `plants` replace, there, what is defined in the rest, and those of
`last` what the overrides define. Clang inlines none of the functions
`not_inlined` (by their symbols), so that an override of one replaces it for its
callers in its own file too. It may still use there what it learned of the real
body, such as a constant that it returns: list none that returns a plain value
and not, as a StatusOr is, through memory. The output groups `roots` and `all`
are the two, for replaced_names below.

Without `asserts` all is compiled as a release is, with NDEBUG. `flags` are more
of the compiler's, for all of it.
"""

load("@rules_cc//cc/common:cc_info.bzl", "CcInfo")
load("//test/qemu:host_only.bzl", "HOST_ONLY_COMPATIBLE")

# The tags of a library that only a `bitcode` reads. Without them `//...` names
# it, and so compiles, archives and links it as native code that nothing uses:
# the proofs have 4,000. //tools:proof_libraries_test wants the tag on each.
NOT_BUILT_NATIVELY = ["manual"]

_FLAGS = [
    "-emit-llvm",
    "-O2",
    "-fno-jump-tables",
    "-mllvm",
    "-phi-node-folding-threshold=0",
    "-mllvm",
    "-two-entry-phi-node-folding-threshold=0",
    "-mllvm",
    "-speculate-one-expensive-inst=false",
    # Two branches stay two: folded into one, they read the value of an empty
    # std::optional, or of a StatusOr with an error, before the check that there
    # is one, and nothing has set that memory.
    "-mllvm",
    "-bonus-inst-threshold=0",
]

def _transition_impl(settings, attr):
    copt = settings["//command_line_option:copt"] + _FLAGS
    if not attr.asserts:
        copt = copt + ["-DNDEBUG"]
    copt = copt + attr.flags
    for function in attr.not_inlined:
        copt = copt + ["-mllvm", "-force-attribute=%s:noinline" % function]
    return {"//command_line_option:copt": copt}

_bitcode_transition = transition(
    implementation = _transition_impl,
    inputs = ["//command_line_option:copt"],
    outputs = ["//command_line_option:copt"],
)

def _objects(info, only_owner = None):
    objects = []
    for input in info[CcInfo].linking_context.linker_inputs.to_list():
        if only_owner != None and input.owner != only_owner:
            continue
        for library in input.libraries:
            objects.extend(
                library.pic_objects if library.pic_objects else library.objects,
            )
    return objects

def _link(ctx, out, arguments, inputs):
    ctx.actions.run(
        executable = ctx.executable._llvm_link,
        arguments = [arguments],
        inputs = inputs,
        outputs = [out],
        tools = [ctx.attr._lib[DefaultInfo].files],
        mnemonic = "BitcodeLink",
    )

def _own_objects(targets):
    objects = []
    for target in targets:
        objects.extend(_objects(target, target.label))
    return objects

def _link_only_needed(ctx, objects, overrides, out):
    roots = ctx.actions.declare_file(ctx.label.name + "_roots.bc")
    of_roots = _objects(ctx.attr.dep[0], ctx.attr.dep[0].label) + overrides
    last = _own_objects(ctx.attr.last)
    args = ctx.actions.args()
    args.add("-o", roots)
    args.add_all(of_roots)
    args.add_all(last, before_each = "--override")
    _link(ctx, roots, args, of_roots + last)

    all = ctx.actions.declare_file(ctx.label.name + "_all.bc")
    args = ctx.actions.args()
    args.add("-o", all)
    args.add_all(objects)
    plants = _own_objects(ctx.attr.plants)
    args.add_all(plants, before_each = "--override")
    _link(ctx, all, args, objects + plants)

    # The flag is for the files after the first: what the roots define stays,
    # so an override needs no other.
    args = ctx.actions.args()
    args.add("--only-needed")
    args.add("-o", out)
    args.add(roots)
    args.add(all)
    _link(ctx, out, args, [roots, all])
    return {"all": depset([all]), "roots": depset([roots])}

def _bitcode_impl(ctx):
    objects = _objects(ctx.attr.dep[0])
    overrides = _own_objects(ctx.attr.overrides)
    out = ctx.actions.declare_file(ctx.label.name + ".bc")
    parts = {}
    if ctx.attr.only_needed:
        parts = _link_only_needed(ctx, objects, overrides, out)
    else:
        args = ctx.actions.args()
        args.add("-o", out)
        args.add_all(objects)
        args.add_all(overrides, before_each = "--override")
        _link(ctx, out, args, objects + overrides)
    return [DefaultInfo(files = depset([out])), OutputGroupInfo(**parts)]

bitcode = rule(
    implementation = _bitcode_impl,
    attrs = {
        "dep": attr.label(providers = [CcInfo], cfg = _bitcode_transition),
        "overrides": attr.label_list(
            providers = [CcInfo],
            cfg = _bitcode_transition,
        ),
        "only_needed": attr.bool(),
        "not_inlined": attr.string_list(),
        "last": attr.label_list(
            providers = [CcInfo],
            cfg = _bitcode_transition,
        ),
        "asserts": attr.bool(default = True),
        "flags": attr.string_list(),
        "plants": attr.label_list(
            providers = [CcInfo],
            cfg = _bitcode_transition,
        ),
        "_llvm_link": attr.label(
            default = "@dcfs_llvm//:bin/llvm-link",
            executable = True,
            cfg = "exec",
            allow_single_file = True,
        ),
        "_lib": attr.label(default = "@dcfs_llvm//:lib", cfg = "exec"),
        "_allowlist_function_transition": attr.label(
            default = (
                "@bazel_tools//tools/allowlists/function_transition_allowlist"
            ),
        ),
    },
)

def replaced_names(name, bc):
    """The symbols that the overrides of `bc` (only_needed) and the rest define.

    One a line in NAME.txt. A function that is in line on both sides (weak),
    from a header, is not one; one that is so on one side alone is.
    """
    for part in ["roots", "all"]:
        native.filegroup(
            name = name + "_" + part,
            srcs = [bc],
            output_group = part,
        )
    nm = ("$(location @dcfs_llvm//:bin/llvm-nm) --defined-only " +
          "--extern-only --format=just-symbols ")
    symbols = {
        (part, weak): "<(%s%s $(location :%s_%s) | sort -u)" %
                      (nm, weak, name, part)
        for part in ["roots", "all"]
        for weak in ["", "--no-weak"]
    }
    native.genrule(
        name = name,
        srcs = [
            ":" + name + "_roots",
            ":" + name + "_all",
            "@dcfs_llvm//:lib",
            "@dcfs_llvm//:bin/llvm-nm",
        ],
        outs = [name + ".txt"],
        cmd = ("export LC_ALL=C; { " +
               "comm -12 %s %s; " % (
                   symbols[("roots", "--no-weak")],
                   symbols[("all", "")],
               ) +
               "comm -12 %s %s; } | sort -u > $@" % (
                   symbols[("roots", "")],
                   symbols[("all", "--no-weak")],
               )),
        target_compatible_with = HOST_ONLY_COMPATIBLE,
    )
