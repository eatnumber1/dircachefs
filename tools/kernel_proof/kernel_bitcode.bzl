# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""The bitcode of a kernel's own C sources, for crux-llvm.

`kernel_bitcode` takes a kernel.org release, lays LKL's architecture over it
(third_party/lkl/README.md says why that one), and compiles the sources of some
calls and a glue of this package by the kernel's own build, to LLVM's text
(kbuild has a rule for it: `make kernel/sys.ll`). They become one module, with
the glue's definitions over the kernel's.
"""

load("@bedrock//bedrock/proof:crux.bzl", "TARGETS")
load("@bedrock//third_party/linux:linux.bzl", "linux_kernel", "llvm_programs")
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

# What the calls on a descriptor need (`edits` below).
DESCRIPTOR_EDITS = [
    # The two low bits of a descriptor's file say what is to be undone after
    # its use, in a process with more threads than one, or for a file with a
    # position. Where one is set (CLONED_FD), crux-llvm still ends with an
    # error, so nothing is hidden by not looking at them.
    (
        "include/linux/file.h",
        "s/\\(\\(struct file \\*\\)\\(\\(f\\)\\.word & .*/" +
        "((struct file *)(f).word)/",
    ),
    ("include/linux/file.h", "s/fd\\.word & FDPUT_FPUT/0/"),
]

# A pointer that is an errno (ERR_PTR) is a number, which crux-llvm compares
# with no pointer. The glue has these three, of error_pointers.h.
ERROR_POINTER_EDITS = [
    (
        "include/linux/err.h",
        "s/return \\(void \\*\\) error;/return kernel_proof_error(error);/",
    ),
    (
        "include/linux/err.h",
        "s/IS_ERR_VALUE\\(\\(unsigned long\\)ptr\\)/" +
        "kernel_proof_is_error(ptr)/",
    ),
    (
        "include/linux/err.h",
        "s/return \\(long\\) ptr;/return kernel_proof_error_of(ptr);/",
    ),
    (
        "include/linux/err.h",
        "s/^#define MAX_ERRNO.*/&\\n" +
        "void *kernel_proof_error(long error);\\n" +
        "bool kernel_proof_is_error(const void *pointer);\\n" +
        "long kernel_proof_error_of(const void *pointer);/",
    ),
]

# The caller's memory is the glue's: a copy to it is inlined here from 7.0 on.
COPY_TO_USER_EDITS = [
    (
        "include/linux/uaccess.h",
        "s/return _(inline_)?copy_to_user\\(to, from, n\\);/" +
        "return kernel_proof_copy_to_user(to, from, n);/",
    ),
    (
        "include/linux/uaccess.h",
        "s/^#include <linux\\/instrumented.h>/&\\n" +
        "unsigned long kernel_proof_copy_to_user(void __user *to, " +
        "const void *from, unsigned long length);/",
    ),
]

# The table of access modes, which crux-llvm would search all of memory for.
ACCESS_MODE_EDIT = (
    "include/linux/fs.h",
    "s/^#define ACC_MODE\\(x\\) .*/#define ACC_MODE(x) " +
    "(((x) \\& O_ACCMODE) == O_RDONLY ? MAY_READ : " +
    "((x) \\& O_ACCMODE) == O_WRONLY ? MAY_WRITE : " +
    "MAY_READ | MAY_WRITE)/",
)

# LKL has no swap, so that no file is one of it.
SWAP_EDIT = (
    "include/linux/fs.h",
    "s/^#ifdef CONFIG_SWAP/#if 1/",
)

# From 7.0 on: a guard that is given no lock notes with the number 1, in place
# of a lock's address, that it holds, and asks whether that is an errno. Any
# address does.
GUARD_EDIT = (
    "include/linux/cleanup.h",
    "s/\\.lock = \\(void\\*\\)1/.lock = (void *)\"held\"/",
)

# As dcfs's bitcode (@bedrock//bedrock/proof:bitcode.bzl): no jump tables and no
# speculation. The kernel's short wchar_t would be a module flag at odds with
# the C library's, and no debug records are read.
_FLAGS = ("-fno-short-wchar -g0 -fno-jump-tables " +
          "-mllvm -phi-node-folding-threshold=0 " +
          "-mllvm -two-entry-phi-node-folding-threshold=0 " +
          "-mllvm -speculate-one-expensive-inst=false " +
          "-mllvm -bonus-inst-threshold=0")

_TOOLCHAIN = [
    "LLVM=1",
    "CLANG_TARGET_FLAGS_lkl=x86_64-linux-gnu",
    "HOSTCC=clang",
    "MAKE={tools}/make",
    "SHELL=/bin/bash",
    "CONFIG_SHELL=/bin/sh",
    "HOSTLDFLAGS=-static",
    "KCFLAGS=" + _FLAGS,
]

_LLVM_BINUTILS = llvm_programs([
    "llvm-ar",
    "llvm-nm",
    "llvm-objcopy",
    "llvm-objdump",
    "llvm-readelf",
    "llvm-strip",
])

# Of the kernel's text: crux-llvm 0.12 knows no struct without fields, and
# refuses an asm, of which these sources have only the empty one that is a
# barrier to the compiler.
# Nothing is kept for its own sake (llvm.used), so that the link takes what the
# calls need.
_REWRITE = ("-e '/^@llvm\\.(compiler\\.)?used = /d' " +
            "-e '/^ *(tail )?call void asm sideeffect \"\", " +
            "\"[^\"]*~\\{memory\\}[^\"]*\"\\(\\)/d' " +
            "-e 's/^(%(struct|union)[^ ]* = type) opaque/\\1 { i64 }/'")

# For a `rewrite`: an empty asm that hands back its operand is that operand.
OPERAND_REWRITE = (
    "s/= (tail )?call i64 asm \"\", \"=r,0,[^\"]*\"\\(i64 " +
    "(range\\([^)]*\\) )?(%[A-Za-z0-9_.]+)\\).*/= add i64 \\3, 0/"
)

# For a `rewrite`: a value that LLVM calls poison is any value.
POISON_REWRITE = "s/([ ,(])poison([,) ]|$$)/\\1undef\\2/g"

def kernel_bitcode(
        name,
        tarball,
        patch,
        sources = CREDENTIAL_SOURCES,
        glue = "kernel_glue",
        glue_in = "kernel",
        glue_includes = [],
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
      glue_includes: headers here that the glue includes, as "dcfs_HEADER".
      edits: what the sources need before crux-llvm can read them, each a file
        and a sed expression, which must change it.
      rewrite: more of _REWRITE, for these sources.
      plant: a break in the kernel, for a proof that must find it: one more of
        `edits`.
    """
    glue_target = "%s/dcfs_%s" % (glue_in, glue)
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
        overlay = "//third_party/lkl:arch_lkl",
        patches = [patch],
        added = {
            "%s/dcfs_%s" % (glue_in, source): source
            for source in [glue + ".c", glue + ".h"] + glue_includes
        },
        edits = ["%s=%s" % edit for edit in edits + ([plant] if plant else [])],
        # kbuild enters the directories of arch/lkl twice for these targets: two
        # jobs then compile one file at once, and the later one finds its files
        # gone ("fixdep: error opening file"). It is 10 s of work.
        one_job = True,
    )
    text = "$(location :" + name + "_ll.%s)"
    settings = {
        "tags": [KERNEL_CODE],
        "target_compatible_with": TARGETS,
    }
    native.genrule(
        name = name + "_linked",
        srcs = [":%s_ll.%s" % (name, key) for key in keys + ["glue"]] + [
            "@dcfs_llvm//:lib",
        ],
        outs = [name + "_linked.ll"],
        cmd = ("$(location @dcfs_llvm//:bin/llvm-link) -S -o $@ " +
               " ".join([text % key for key in keys]) +
               " --override=" + text % "glue"),
        tools = ["@dcfs_llvm//:bin/llvm-link", "@dcfs_llvm//:llvm-link"],
        **settings
    )
    native.genrule(
        name = name + "_rewritten",
        srcs = [name + "_linked.ll"],
        outs = [name + "_rewritten.ll"],
        cmd = "sed -E " + _REWRITE + rewrite + " $< >$@",
        **settings
    )
    native.genrule(
        name = name,
        srcs = [name + "_rewritten.ll", "@dcfs_llvm//:lib"],
        outs = [name + ".bc"],
        cmd = "$(location @dcfs_llvm//:bin/llvm-as) -o $@ " +
              "$(location " + name + "_rewritten.ll)",
        tools = ["@dcfs_llvm//:bin/llvm-as", "@dcfs_llvm//:llvm-as"],
        **settings
    )
