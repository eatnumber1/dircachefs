# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The bitcode of a kernel's own C sources, for crux-llvm.

`kernel_bitcode` takes a kernel.org release, lays LKL's architecture over it
(third_party/lkl/README.md says why that one), and compiles the sources of some
calls and a glue of this package by the kernel's own build, to LLVM's text
(kbuild has a rule for it: `make kernel/sys.ll`). They become one module, with
the glue's definitions over the kernel's.
"""

load("@bedrock//bedrock/proof:crux.bzl", "TARGETS")
load("//third_party/linux:linux.bzl", "linux_kernel")
load("//tools/parser_proof:linked_licences.bzl", "KERNEL_CODE")

# Of the credential calls: the calls (kernel/), the capability rules
# (security/), the boot task that makes them (init/, fs/), and what those call.
CREDENTIAL_SOURCES = [
    "kernel/sys",
    "kernel/capability",
    "kernel/cred",
    "kernel/groups",
    "kernel/ucount",
    "kernel/user",
    "security/commoncap",
    "init/init_task",
    "fs/fs_struct",
    "lib/atomic64",
    "lib/refcount",
    "lib/sort",
    "lib/usercopy",
    "arch/lkl/kernel/irq",
    "arch/lkl/kernel/threads",
    "arch/lkl/lib/string",
]

# As dcfs's bitcode (@bedrock//bedrock/proof:bitcode.bzl): no jump tables and no
# speculation. The kernel's short wchar_t would be a module flag at odds with
# the C library's, and no debug records are read.
_FLAGS = ("-fno-short-wchar -g0 -fno-jump-tables " +
          "-mllvm -phi-node-folding-threshold=0 " +
          "-mllvm -two-entry-phi-node-folding-threshold=0 " +
          "-mllvm -speculate-one-expensive-inst=false " +
          "-mllvm -bonus-inst-threshold=0")

_TOOLCHAIN = ('LLVM=1 CLANG_TARGET_FLAGS_lkl=x86_64-linux-gnu HOSTCC=clang ' +
              'MAKE="$$tools/make" SHELL=/bin/bash CONFIG_SHELL=/bin/sh ' +
              'HOSTLDFLAGS=-static KCFLAGS="' + _FLAGS + '" ')

_LLVM_BINUTILS = ["@dcfs_llvm//:bin/" + name for name in [
    "llvm-ar",
    "llvm-nm",
    "llvm-objcopy",
    "llvm-objdump",
    "llvm-readelf",
    "llvm-strip",
]]

# Of the kernel's text: crux-llvm 0.12 knows no struct without fields, and
# refuses an asm, of which these sources have only the empty one that is a
# barrier to the compiler.
# Nothing is kept for its own sake (llvm.used), so that the link takes what the
# calls need.
_REWRITE = ("-e '/^@llvm\\.(compiler\\.)?used = /d' " +
            "-e '/^ *(tail )?call void asm sideeffect \"\", " +
            "\"[^\"]*~\\{memory\\}[^\"]*\"\\(\\)/d' " +
            "-e 's/^(%(struct|union)[^ ]* = type) opaque/\\1 { i64 }/'")

def _edit(file, expression):
    """Shell that edits `file` of the kernel, and fails if nothing changed."""
    return "\n".join([
        'cp "$$src/%s" "$$work/unedited"' % file,
        "sed -i -E '%s' \"$$src/%s\"" % (expression, file),
        'if cmp -s "$$work/unedited" "$$src/%s"; then' % file,
        '  echo "%s: an edit changes nothing" >&2; exit 1' % file,
        "fi",
    ])

def kernel_bitcode(
        name,
        tarball,
        patch,
        sources = CREDENTIAL_SOURCES,
        glue = "kernel_glue",
        glue_in = "kernel",
        edits = [],
        rewrite = "",
        plant = None):
    """`NAME.bc`: the module of the calls that `sources` of `tarball` have.

    Args:
      name: of the module's target.
      tarball: label of the kernel.org tar.xz release.
      patch: label of the patch that this release and arch/lkl need.
      sources: the kernel's files, without their ".c".
      glue: the glue's C file and header here, without their endings. The kernel
        has them as "dcfs_GLUE".
      glue_in: the kernel's directory that the glue is compiled in.
      edits: what the sources need before crux-llvm can read them, each a file
        and a sed expression, which must change it.
      rewrite: more of _REWRITE, for these sources.
      plant: a break in the kernel, for a proof that must find it: one more of
        `edits`.
    """
    arch = "//third_party/lkl:arch_lkl"
    glue_target = "%s/dcfs_%s" % (glue_in, glue)
    setup = "\n".join([
        'tar -xf "$$exec_root/$(location %s)" -C "$$src"' % arch,
        'patch -s -p1 -d "$$src" -i "$$exec_root/$(location %s)"' % patch,
    ] + [
        'cp "$$exec_root/$(location %s%s)" "$$src/%s%s"' %
        (glue, ending, glue_target, ending)
        for ending in [".c", ".h"]
    ] + [
        _edit(file, expression)
        for file, expression in edits + ([plant] if plant else [])
    ])
    texts = [source + ".ll" for source in sources]
    keys = [source.replace("/", "_") for source in sources]
    linux_kernel(
        name = name + "_ll",
        arch = "lkl",
        tarball = tarball,
        fragments = [],
        make_target = " ".join(texts + [glue_target + ".ll"]),
        outputs = dict(zip(keys, texts) + [("glue", glue_target + ".ll")]),
        toolchain = _TOOLCHAIN,
        extra_tools = _LLVM_BINUTILS,
        extra_used = ["llvm-" + tool for tool in ["ar", "nm", "objdump"]],
        setup = setup,
        setup_srcs = [arch, patch, glue + ".c", glue + ".h"],
        # kbuild enters the directories of arch/lkl twice for these targets: two
        # jobs then compile one file at once, and the later one finds its files
        # gone ("fixdep: error opening file"). It is 10 s of work.
        one_job = True,
    )
    text = "$(location :" + name + "_ll.%s)"
    native.genrule(
        name = name,
        srcs = [":%s_ll.%s" % (name, key) for key in keys + ["glue"]] + [
            "@dcfs_llvm//:lib",
        ],
        outs = [name + ".bc"],
        cmd = ("$(location @dcfs_llvm//:bin/llvm-link) -S -o - " +
               " ".join([text % key for key in keys]) +
               " --override=" + text % "glue" +
               " | sed -E " + _REWRITE + rewrite +
               " | $(location @dcfs_llvm//:bin/llvm-as) -o $@"),
        tags = [KERNEL_CODE],
        target_compatible_with = TARGETS,
        tools = [
            "@dcfs_llvm//:bin/llvm-as",
            "@dcfs_llvm//:bin/llvm-link",
        ],
    )
