# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""linux_kernel: a Linux kernel built from a pinned kernel.org release.

`linux_kernel(name, arch, tarball, fragments, ...)` defines these targets:

- `:NAME_config`, the kernel's `.config`: the `base` configuration of `arch`
  (`defconfig`, `tinyconfig`) with the fragments merged over it, then `make
  olddefconfig`. The action fails when Kconfig dropped or changed an option a
  fragment sets, so a fragment never asks for something it does not get.
  Build this target alone to try a fragment (minutes less than the kernel).
- `:NAME`, the kernel's first output (`outputs`): `linux` for UML, a bzImage
  for a QEMU kernel.

`uml_kernel(name, tarball, config_fragments)` is `linux_kernel` with
`arch = "um"` and the UML outputs. A second kernel (another release, another
fragment list, another architecture) is one more call.

The build runs only declared tools: the repository's pinned clang compiles
it (`CC=clang`, @dcfs_llvm, against its glibc sysroot), and GNU ld, make,
perl, tar, xz, binutils, coreutils and the rest are Debian 13's (`kbuild`,
//third_party/debian: the trixie tree, run through its glibc loader). The
action's PATH is the pinned clang's directory and the wrappers directory of
`kbuild` (one executable per tool, named for it), so a tool of the executor
image is "not found"; `:NAME_toolenv` (a testonly target) records where each tool of
`_USED` resolves. What stays the host's is /bin/bash and /bin/sh (the
genrule's shell and make's), the kernel and its dynamic loader and glibc.

What a QEMU kernel (F1338 S4) passes: `arch = "x86_64"`, `base =
"tinyconfig"`, `fragments` from `kernel_fragment` (kernel_fragment.bzl),
`make_target = "bzImage"`, `outputs = {"bzImage": "arch/x86/boot/bzImage"}`,
`toolchain` = make's `LLVM=1` arguments in place of `_UML_TOOLCHAIN` (its
`LD=` and `CC=` overrides), and `extra_tools` = the llvm binutils and lld of
@dcfs_llvm that `LLVM=1` runs (llvm-ar, llvm-nm, llvm-objcopy, ...), and the
Debian tools of objtool and BTF (qemu_kernel.bzl).
"""

load("//tools:remote_cpus.bzl", "remote_cpus")

def _own(label):
    """The label of a target that this file names, from any module's package."""
    return str(Label(label))

# The program every action runs (kernel_tree.h). Its PATH is the pinned clang's
# directory, then the wrappers of the Debian tools: `$(execpath ...)` of a
# wrapper is <bin>/third_party/debian/<tool>; the wrappers find their tree from
# their own path, so the directory itself goes on PATH, and bison and flex set
# their own BISON_PKGDATADIR and M4. The fragments are held to the .config in
# both actions, on two olddefconfig results: they may be on two compilers
# (cc-option symbols feed Kconfig).
_ACTION = _own("//third_party/linux:kernel_action")
_CLANG = _own("@dcfs_llvm//:bin/clang")

def _quoted(argument):
    """One argument of a genrule's command."""
    return "'%s'" % argument

def _action(mode, flags):
    """A genrule's command: `mode` of kernel_action with `flags`, each a name
    and its value or list of values."""
    words = ["$(execpath %s)" % _ACTION, mode]
    for name, value in flags:
        values = value if type(value) == "list" else [value]
        words += [_quoted("--%s=%s" % (name, v)) for v in values]
    return " ".join(words)

def _source(tarball, kbuild):
    """The flags of what every action unpacks and runs."""
    return [
        ("tarball", "$(execpath %s)" % tarball),
        ("clang", "$(execpath %s)" % _CLANG),
        ("wrapper", "$(execpath %s:flex)" % kbuild),
    ]

def _locations(labels):
    return ["$(execpath %s)" % label for label in labels]

# What LLVM's binaries load besides the host's glibc (their RUNPATH is
# $ORIGIN/../lib; third_party/llvm/README.md, "What @dcfs_llvm is"), declared
# so that an executor loads these and not its own (uml_toolenv_test checks
# it with LD_DEBUG=libs). A hand list, the third copy of lib/*.so* (also
# tools/BUILD.bazel's clang_tidy_inventory_test): it becomes the filegroup that the dcfs_llvm repository
# emits once third_party/llvm/llvm.bzl does.
_LLVM_LIBS = [
    "@dcfs_llvm//:lib/%s" % name
    for name in [
        "libgcc_s.so.1",
        "libstdc++.so.6",
        "libstdc++.so.6.0.30",
        "libz.so.1",
        "libz.so.1.2.13",
    ]
]

# What the build runs of LLVM: the compiler (a link to clang-23; clang.cfg
# beside it names the sysroot and the lld linker), which links the kernel's
# own host programs; the kernel itself is linked by GNU ld.
_LLVM_TOOLS = [
    "@dcfs_llvm//:bin/%s" % name
    for name in ["clang", "clang-23", "ld.lld", "lld"]
]

# What the compiler reads: its configuration, the glibc sysroot, its own
# headers and compiler-rt and libunwind (the cfg's `--rtlib` and
# `--unwindlib`).
_LLVM_DATA = [
    "@dcfs_llvm//:clang_cfg",
    "@dcfs_llvm//:include",
    "@dcfs_llvm//:lib",
    "@dcfs_llvm//sysroot",
]

# Every `make` of the kernel: clang compiles and GNU ld links (--ld-path
# beats the lld that clang.cfg asks for; the arguments between the markers
# are not "unused" in a compile), the build's own host programs (fixdep,
# kconfig) are linked statically so that they need no libc of the host. LD
# is the wrapper that --ld-path names, so the linker whose version the banner
# prints is the one that links. SHELL is bash as arch/um/Makefile asks (its
# vmlinux link and loader script use bash features); CONFIG_SHELL is sh.
_UML_TOOLCHAIN = [
    "LD={tools}/ld",
    "HOSTCC=clang",
    "MAKE={tools}/make",
    "SHELL=/bin/bash",
    "CONFIG_SHELL=/bin/sh",
    "CC=clang --start-no-unused-arguments --ld-path={tools}/ld " +
    "--end-no-unused-arguments",
    "HOSTLDFLAGS=-static",
    "KCFLAGS=-momit-leaf-frame-pointer",
]

# The tools the kernel build runs: each must resolve to a declared input of
# the action (a path under external/), never to the executor image's.
_USED = [
    "ar", "as", "awk", "basename", "cat", "chmod", "clang", "cmp", "cp", "cut",
    "date", "dirname", "echo", "env", "expr", "false", "find", "flex",
    "getconf", "grep", "gzip", "head", "ld", "ln", "ls", "make", "mkdir",
    "mktemp", "mv", "nm", "nproc", "objcopy", "patch", "perl", "printf",
    "readlink",
    "rm", "rmdir", "sed", "sha1sum", "sort", "tail", "tar", "tee", "test",
    "touch", "tr", "true", "uname", "uniq", "wc", "xargs", "xz",
]

# The wrappers the actions' tools are (a wrapper is a `:NAME` target of the
# kbuild package, third_party/debian/trixie.bzl).
# Those of _USED but clang.
_KBUILD_TOOLS = [t for t in _USED if t != "clang"] + ["bc", "bison", "m4"]

# Tools of the executor's image that no kernel action may reach. Each is one
# the 6.18 build adapts to silently, or one that would make the bytes depend
# on the image: binutils and compilers beside the ones declared (cc, c++, g++,
# ld.bfd, ld.gold, objdump, readelf, strip, ranlib); pahole (init/Kconfig
# PAHOLE_VERSION gates the BTF options; a kernel with BTF names it in
# extra_used and so leaves this list); rustc and bindgen
# (scripts/Kconfig.include, availability probes: UML selects HAVE_RUST); git (scripts/setlocalversion appends its
# state to the release); python3 of the image (drivers/gpu/drm/msm/Kconfig
# probes `import lxml`, and a host's python3 could answer it differently on
# two executors).

# python3 is exempt where a kernel names it in extra_used (BTF: F1541, because
# resolve_btfids' libbpf runs scripts/bpf_doc.py): the one it runs is the
# wrapper of //third_party/debian:python3, a pinned python3.13 in a tree of its
# own, so the Kconfig probes stay stable (python3 is always there, at one
# version, with no lxml). It is the kernel's own build dependency, not Python
# of ours (the repository's Python freeze does not apply), and nothing else
# uses it: no guest tree, no other host tool, no UML kernel (still absent).
_ABSENT = [
    "bindgen", "c++", "cc", "g++", "git", "ld.bfd", "ld.gold", "objdump",
    "pahole", "python3", "ranlib", "readelf", "rustc", "strip",
]

def linux_kernel(
        name,
        arch,
        tarball,
        fragments,
        base = "defconfig",
        kbuild = "//third_party/debian",
        make_target = "linux",
        outputs = {
            "linux": "linux",
            "stub_exe": "arch/um/kernel/skas/stub_exe",
        },
        toolchain = _UML_TOOLCHAIN,
        extra_tools = [],
        library_tree = None,
        eu_search = None,
        extra_used = [],
        overlay = None,
        patches = [],
        added = {},
        edits = [],
        one_job = False,
        visibility = None):
    """Builds one configuration of the kernel of `tarball`.

    Args:
      name: the target of the first output (`:NAME_config` is the .config).
      arch: make's ARCH (`um`, `x86_64`).
      tarball: label of the kernel.org tar.xz release.
      fragments: labels of the Kconfig fragments merged over `base`. No
        option is set by two of them.
      base: the make target that writes the starting .config (`defconfig`,
        `tinyconfig`).
      kbuild: the package (`//third_party/debian`) of the build's tools: a
        `:trixie_host_tree` and one `:TOOL` wrapper per tool of
        `_KBUILD_TOOLS`.
      make_target: the make target that builds the kernel.
      outputs: files of the build tree (relative to its O=) to keep, by key;
        the first is `:NAME`, each later one `:NAME_KEY` (testonly). The
        files are `:NAME.KEY`.
      toolchain: make arguments that name the compiler, linker and shells;
        {tools} is the directory of the wrappers and {work} the scratch
        directory.
      extra_tools: labels added to the build's tools (for `LLVM=1`, the llvm
        binutils).
      library_tree: label of the Debian tree whose libelf, zlib and zstd the
        kernel's host programs link (CPATH={work}/hostinc and
        LIBRARY_PATH={work}/hostlib in `toolchain`).
      eu_search: label of the C file compiled to {work}/eu_search.o for them.
      extra_used: names of tools the build runs besides `_USED`, which
        `:NAME_toolenv` records where they resolve to as well, and which are
        not looked for as "absent" (pahole, for a kernel with BTF).
      overlay: label of a tar file unpacked over the source. This and the next
        three are done before every make, in this order.
      patches: labels of patches (`patch -p1`, from the source's root) applied
        to the source.
      added: labels of files copied into the source, by their paths there.
      edits: what is changed in the source, each a file and a sed -E
        expression, which must change it.
      one_job: whether make runs one job at a time, for a `make_target` that
        kbuild would make twice at once.
      visibility: of every target.
    """
    # What every action gets: its PATH reaches exactly the pinned clang's
    # directory and the kbuild wrappers.
    source = _source(tarball, kbuild)
    setup_srcs = []
    if library_tree:
        source += [
            ("library_tree", "$(execpath %s)" % library_tree),
            ("eu_search", "$(execpath %s)" % eu_search),
        ]
        setup_srcs = [eu_search]
    if overlay:
        source.append(("overlay", "$(execpath %s)" % overlay))
        setup_srcs.append(overlay)
    source += [
        ("patch", _locations(patches)),
        ("add", ["%s=$(execpath %s)" % item for item in added.items()]),
        ("edit", ["%s=%s" % edit for edit in edits]),
    ]
    setup_srcs += patches + added.values()
    build = source + [
        ("make_arg", ["-s", "ARCH=" + arch] + toolchain),
        ("fragment", _locations(fragments)),
    ]

    # A genrule's tools bring no runfiles, and a wrapper finds its tree beside
    # it, in its own (the exec) configuration: the tree is a tool as well.
    kbuild_root = kbuild + ":trixie_host_tree"
    tools = ([_ACTION] + _LLVM_TOOLS + extra_tools + [kbuild_root] +
             ["%s:%s" % (kbuild, t) for t in _KBUILD_TOOLS])
    llvm_inputs = _LLVM_LIBS + _LLVM_DATA
    keys = list(outputs.keys())
    native.genrule(
        name = name + "_config",
        srcs = [tarball] + llvm_inputs + fragments + setup_srcs,
        outs = [name + ".config"],
        cmd = _action("config", build + [
            ("base", base),
            ("output", ".config=$@"),
        ]),
        tools = tools,
        visibility = visibility,
    )
    native.genrule(
        name = name + "_build",
        srcs = [tarball, ":" + name + "_config"] +
               llvm_inputs + fragments + setup_srcs,
        outs = ["%s.%s" % (name, k) for k in keys],
        cmd = _action("build", build + [
            ("config", "$(execpath :%s_config)" % name),
            ("target", make_target.split(" ")),
            ("jobs", ["1"] if one_job else []),
            ("output", [
                "%s=$(execpath :%s.%s)" % (outputs[k], name, k)
                for k in keys
            ]),
        ]),
        # The kernel's make is parallel: ask the executor for the cores
        # (remote_cpus: 16 gave 19 and 26 s of make where 3 took 141 s).
        exec_properties = {} if one_job else remote_cpus(16, 8192),
        tools = tools,
        visibility = visibility,
    )
    native.filegroup(
        name = name,
        srcs = [":%s.%s" % (name, keys[0])],
        visibility = visibility,
    )
    for k in keys[1:]:
        native.filegroup(
            name = "%s_%s" % (name, k),
            srcs = [":%s.%s" % (name, k)],
            testonly = 1,
            visibility = visibility,
        )

    # What the actions' PATH reaches (the environment of every action above,
    # no unpacking), for :uml_toolenv_test: for each tool of the executor's
    # image that a kernel build must not depend on, whether it is found.
    native.genrule(
        name = name + "_toolenv",
        testonly = 1,
        srcs = [tarball] + llvm_inputs + setup_srcs,
        outs = [name + ".toolenv"],
        cmd = _action("toolenv", source + [
            ("used", _USED + extra_used),
            ("absent", [t for t in _ABSENT if t not in extra_used]),
        ]) + " > $@",
        tools = tools,
        visibility = visibility,
    )

def uml_kernel(name, tarball, config_fragments, patches = [], visibility = None):
    """Builds the `linux` executable of one UML configuration.

    `:NAME_stub_exe` is the stub executable the build embeds in it.

    Args:
      name: the target of the executable.
      tarball: label of the kernel.org tar.xz release.
      config_fragments: labels of the Kconfig fragments merged over the
        ARCH=um defconfig. No option is set by two of them.
      patches: as linux_kernel's.
      visibility: of every target.
    """
    linux_kernel(
        name = name,
        arch = "um",
        tarball = tarball,
        fragments = config_fragments,
        patches = patches,
        visibility = visibility,
    )

# make's arguments for a tree that is prepared, not built: LLVM=1 as the QEMU
# kernels, objtool and BTF off (they run tools of the Debian tree that the
# headers and compile commands do not need: `install`, libelf, pahole).
_PREPARE_ARGS = [
    "LLVM=1",
    "HOSTCC=clang",
    "MAKE={tools}/make",
    "SHELL=/bin/bash",
    "CONFIG_SHELL=/bin/sh",
    "HOSTLDFLAGS=-static",
]

def _linux_prepared_tree_run_impl(
        name,
        visibility,
        tarball,
        config,
        compile_files,
        command,
        out,
        outs,
        srcs,
        tools,
        tags,
        testonly):
    kbuild = _own("//third_party/debian:flex").removesuffix(":flex")
    kbuild_tools = [
        "%s:%s" % (kbuild, tool)
        for tool in ["trixie_host_tree"] + _KBUILD_TOOLS + ["diff", "pahole"]
    ]
    llvm_binutils = ["@dcfs_llvm//:bin/" + n for n in [
        "llvm-ar",
        "llvm-nm",
        "llvm-objcopy",
        "llvm-objdump",
        "llvm-readelf",
        "llvm-strip",
    ]]
    native.genrule(
        name = name,
        srcs = [tarball, config] +
               [_own(label) for label in _LLVM_LIBS + _LLVM_DATA] + srcs,
        outs = [out] + outs,
        cmd = " ".join([
            _action("run", _source(tarball, kbuild) + [
                ("make_arg", ["ARCH=x86_64"] + _PREPARE_ARGS),
                ("config", "$(execpath %s)" % config),
                ("target", compile_files),
            ]),
            "--",
        ] + [_quoted(word) for word in command] + ["> $(execpath %s)" % out]),
        # No CPUs asked for: the parallel part is `make prepare`, 1 to 2 s,
        # and the analysis that follows ran twice as long on the 6 CPUs that
        # 4 compute units give as on the 3 an action gets by default
        # (306 s against 140 s, two runs each, 2026-12-23).
        tags = tags,
        testonly = testonly,
        tools = [_ACTION] + kbuild_tools +
                [_own(label) for label in _LLVM_TOOLS + llvm_binutils] + tools,
        visibility = visibility,
    )

# A symbolic macro, so that a package of another module can call it: Bazel asks
# whether a target that the macro names is visible to this package, not to the
# caller's (https://bazel.build/extending/macros), so the tools of the kernel
# build stay closed to every other package (KBUILD_USERS).
linux_prepared_tree_run = macro(
    implementation = _linux_prepared_tree_run_impl,
    doc = """Runs a program in a kernel tree that is prepared, not built.

    The tree is the x86-64 source of `tarball` with `config` as its .config
    (the action fails if `make olddefconfig` would change it, so the tree is
    what that kernel is built from), `make prepare` run, and `compile_files`
    compiled with `V=1`: {work}/compile.log has the compile command that
    kbuild gives each. The program runs in the build directory (`O=`).
    The compiler is the pinned clang and the tools are the Debian tree's, as
    `linux_kernel`'s (the top of this file).
    """,
    attrs = {
        "command": attr.string_list(
            configurable = False,
            doc = "the program and its arguments, as words of a genrule's " +
                  "cmd with {src} for the source, {work} for the scratch " +
                  "directory and {root} for the action's directory, from " +
                  "which $(execpath) names a file.",
            mandatory = True,
        ),
        "compile_files": attr.string_list(
            configurable = False,
            doc = "make targets (`fs/fuse/readdir.o`) whose command is logged.",
            mandatory = True,
        ),
        "config": attr.label(
            configurable = False,
            doc = "the kernel's .config (`NAME_config` of a kernel).",
            mandatory = True,
        ),
        "out": attr.output(
            doc = "the file of the program's standard output. Its name, and " +
                  "those of `outs`, start with the target's.",
            mandatory = True,
        ),
        "outs": attr.output_list(
            doc = "the other files the program writes.",
        ),
        "srcs": attr.label_list(
            configurable = False,
            doc = "what `command` reads.",
        ),
        "tags": attr.string_list(
            configurable = False,
            doc = "of the genrule.",
        ),
        "tarball": attr.label(
            configurable = False,
            doc = "the kernel.org tar.xz release.",
            mandatory = True,
        ),
        "testonly": attr.bool(
            configurable = False,
            doc = "of the genrule.",
        ),
        "tools": attr.label_list(
            configurable = False,
            doc = "what `command` runs.",
        ),
    },
)
