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

# Every action starts here: the PATH (the pinned clang's directory, then the
# wrappers of the Debian tools: `$(execpath ...)` of a wrapper is
# <bin>/third_party/debian/<tool>; the wrappers find their tree from their own
# path, so the directory itself goes on PATH; bison and flex set their own
# BISON_PKGDATADIR and M4), a scratch directory and the pinned build identity.
_ENV = """
set -eu
exec_root=$$PWD
flex=$(execpath __KBUILD__:flex)
clang=$(execpath @dcfs_llvm//:bin/clang)
tools=$$exec_root/$${flex%/*}
llvm=$$exec_root/$${clang%/*}
export PATH="$$llvm:$$tools"
work=$$(mktemp -d)
trap 'rm -rf "$$work"' EXIT
export KBUILD_BUILD_TIMESTAMP='Thu Jan  1 00:00:00 UTC 1970'
export KBUILD_BUILD_USER=dcfs KBUILD_BUILD_HOST=dcfs KBUILD_BUILD_VERSION=1
"""

# The kernel source of an action that builds: unpacked from the tarball.
_UNPACK = """
tar -xJf $(location {tarball}) -C "$$work"
src=$$(echo "$$work"/linux-*)
"""

# check_fragments CONFIG FRAGMENT...: a line is `CONFIG_X=value` or `#
# CONFIG_X is not set`, and CONFIG must hold exactly that line. Kconfig
# silently drops an option with unmet dependencies, so this proves a fragment
# got what it asked for. Refused too: an option in two fragments (no override
# order), and a fragment with no final newline (merge_config.sh would glue its
# last line to the next fragment's first). It runs in both actions, on two
# olddefconfig results: they may be on two compilers (cc-option symbols feed
# Kconfig).
_CHECK = """
check_fragments() {
  config=$$1
  shift
  bad=0
  symbols=$$work/symbols
  : >"$$symbols"
  for fragment in "$$@"; do
    if [ -s "$$fragment" ] && [ -n "$$(tail -c 1 "$$fragment")" ]; then
      echo "linux_kernel: $$fragment does not end in a newline" >&2
      bad=1
    fi
    while IFS= read -r line || [ -n "$$line" ]; do
      case "$$line" in
        '# CONFIG_'*' is not set')
          name=$${line#"# "}
          name=$${name% is not set}
          printf '%s %s\\n' "$$name" "$$fragment" >>"$$symbols"
          if ! grep -qxF -- "$$line" "$$config"; then
            echo "linux_kernel: $$fragment: \"$$line\" is not in the config:" \
                "the symbol is set, or does not exist or has unmet" \
                "dependencies (then Kconfig omits the line: drop it)" >&2
            bad=1
          fi ;;
        '# CONFIG_'*)
          echo "linux_kernel: $$fragment: malformed, want exactly" \
              "'# CONFIG_NAME is not set': $$line" >&2
          bad=1 ;;
        '#'*)
          # A near-miss of a not-set line ('#CONFIG_X is not set', two spaces)
          # would enforce nothing: only a plain comment may start with '#'.
          if printf '%s\\n' "$$line" | grep -Eq '^#[[:space:]]*CONFIG_'; then
            echo "linux_kernel: $$fragment: malformed, want exactly" \
                "'# CONFIG_NAME is not set': $$line" >&2
            bad=1
          fi ;;
        '') ;;
        CONFIG_*=*)
          name=$${line%%=*}
          printf '%s %s\\n' "$$name" "$$fragment" >>"$$symbols"
          if ! grep -qxF -- "$$line" "$$config"; then
            echo "linux_kernel: $$fragment: $$line is not in the config" \
                "(Kconfig dropped or changed it)" >&2
            bad=1
          fi ;;
        *)
          echo "linux_kernel: $$fragment: not an option line: $$line" >&2
          bad=1 ;;
      esac
    done <"$$fragment"
  done
  for name in $$(cut -d' ' -f1 "$$symbols" | sort | uniq -d); do
    echo "linux_kernel: $$name is set by more than one fragment:" \
        "$$(grep "^$$name " "$$symbols" | cut -d' ' -f2 | tr '\\n' ' ')" >&2
    bad=1
  done
  test "$$bad" = 0
}
"""

# defconfig, the fragments, olddefconfig, then the check.
_CONFIGURE = """
__MAKE____BASE__
"$$src/scripts/kconfig/merge_config.sh" -m -O "$$work/build" \
    "$$work/build/.config" __FRAGMENTS__ >/dev/null
__MAKE__olddefconfig
check_fragments "$$work/build/.config" __FRAGMENTS__
"""

# What LLVM's binaries load besides the host's glibc (their RUNPATH is
# $ORIGIN/../lib; third_party/llvm/README.md, "What @dcfs_llvm is"), declared
# so that an executor loads these and not its own (uml_toolenv_test checks
# it with LD_DEBUG=libs). A hand list, the third copy of lib/*.so* (also
# tools/BUILD.bazel's clang_tidy_inventory_test; libicui18n is listed and
# nothing needs it): it becomes the filegroup that the dcfs_llvm repository
# emits once third_party/llvm/llvm.bzl does.
_LLVM_LIBS = [
    "@dcfs_llvm//:lib/%s" % name
    for name in [
        "libgcc_s.so.1",
        "libicudata.so.72",
        "libicudata.so.72.1",
        "libicui18n.so.72",
        "libicui18n.so.72.1",
        "libicuuc.so.72",
        "libicuuc.so.72.1",
        "liblzma.so.5",
        "liblzma.so.5.4.1",
        "libstdc++.so.6",
        "libstdc++.so.6.0.30",
        "libxml2.so.2",
        "libxml2.so.2.9.14",
        "libz.so.1",
        "libz.so.1.2.13",
    ]
]

# What the build runs of LLVM: the compiler (a link to clang-22; clang.cfg
# beside it names the sysroot and the lld linker), which links the kernel's
# own host programs; the kernel itself is linked by GNU ld.
_LLVM_TOOLS = [
    "@dcfs_llvm//:bin/%s" % name
    for name in ["clang", "clang-22", "ld.lld", "lld"]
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
_UML_TOOLCHAIN = (
    'LD="$$tools/ld" ' +
    'HOSTCC=clang MAKE="$$tools/make" SHELL=/bin/bash ' +
         'CONFIG_SHELL=/bin/sh ' +
         'CC="clang --start-no-unused-arguments --ld-path=$$tools/ld ' +
         '--end-no-unused-arguments" HOSTLDFLAGS=-static ' +
         'KCFLAGS=-momit-leaf-frame-pointer ')

# A kernel script that starts with `#!` and is executable is run by the kernel
# itself, through the interpreter it names: `#!/usr/bin/perl` is the image's
# perl, outside every check of `used` and `path`. `#!/usr/bin/env NAME` looks
# NAME up on the PATH (the wrappers only), so it is safe; the host's /bin/sh
# and /bin/bash are the shells the actions run in anyway. Every other script
# (awk, sed, make, perl and python3 by an absolute path: the Makefiles that
# run one name its interpreter as `perl FILE` or `awk -f FILE`, and the kernel
# never execs it) loses its execute permission after unpacking, so that a build
# that did exec one would fail, not run the image's interpreter.
_DEFANG = """
find "$$src" -type f -perm /111 | while IFS= read -r file; do
  IFS= read -r line <"$$file" || true
  case "$$line" in
    '#!'*)
      set -- $${line#'#!'}
      case "$${1:-}" in
        /usr/bin/env|/bin/sh|/bin/bash) ;;
        *) chmod a-x "$$file" ;;
      esac ;;
  esac
done
"""

# `shebang LINE FILE` for each executable script of the unpacked source (after
# _DEFANG), for uml_toolenv_test: the `#!` line of every file the kernel would
# exec itself.
_SHEBANGS = """
find "$$src" -type f -perm /111 | sort | while IFS= read -r file; do
  IFS= read -r line <"$$file" || true
  case "$$line" in
    '#!'*) echo "shebang $$line $${file#"$$src"/}" ;;
  esac
done
"""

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
        setup = "",
        setup_srcs = [],
        extra_used = [],
        patches = [],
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
      toolchain: make arguments that name the compiler, linker and shells,
        after `ARCH=`; ends in a space.
      extra_tools: labels added to the build's tools (for `LLVM=1`, the llvm
        binutils).
      setup: shell run in both actions after the source is unpacked and
        before the first `make` (it may use `$$work`, `$$exec_root` and the
        PATH; `$$` stands for a shell `$`, as in a genrule's cmd).
      setup_srcs: labels of the files `setup` reads.
      extra_used: names of tools the build runs besides `_USED`, which
        `:NAME_toolenv` records where they resolve to as well, and which are
        not looked for as "absent" (pahole, for a kernel with BTF).
      patches: labels of patches (`patch -p1`, from the source's root) applied
        to the unpacked source before it is configured, in this order.
      one_job: whether make runs one job at a time, for a `make_target` that
        kbuild would make twice at once.
      visibility: of every target.
    """
    # The environment of every action: what its PATH reaches is exactly the
    # pinned clang's directory and the kbuild wrappers.
    make = ('make -s -C "$$src" O="$$work/build" ARCH=%s ' % arch +
            toolchain)
    env = _ENV.replace("__KBUILD__", kbuild)
    prologue = (env + _UNPACK.format(tarball = tarball) + _DEFANG +
                (setup + "\n" if setup else ""))
    # A genrule's tools bring no runfiles, and a wrapper finds its tree beside
    # it, in its own (the exec) configuration: the tree is a tool as well.
    kbuild_root = kbuild + ":trixie_host_tree"
    tools = (_LLVM_TOOLS + extra_tools + [kbuild_root] +
             ["%s:%s" % (kbuild, t) for t in _KBUILD_TOOLS])
    llvm_inputs = _LLVM_LIBS + _LLVM_DATA
    frags = " ".join(["$(location %s)" % f for f in fragments])
    keys = list(outputs.keys())

    # Before the configuration too: a patch may add an option.
    apply_patches = "".join([
        'patch -p1 -d "$$src" -i "$$exec_root/$(location %s)"\n' % p
        for p in patches
    ])
    native.genrule(
        name = name + "_config",
        srcs = [tarball] + llvm_inputs + fragments + patches + setup_srcs,
        outs = [name + ".config"],
        cmd = (prologue + _CHECK + apply_patches +
               _CONFIGURE.replace("__MAKE__", make).replace(
                   "__BASE__",
                   base,
               ).replace("__FRAGMENTS__", frags) +
               'cp "$$work/build/.config" $@\n'),
        tools = tools,
        visibility = visibility,
    )
    native.genrule(
        name = name + "_build",
        srcs = [tarball, ":" + name + "_config"] +
               llvm_inputs + fragments + patches + setup_srcs,
        outs = ["%s.%s" % (name, k) for k in keys],
        cmd = (prologue + _CHECK + apply_patches +
               'mkdir "$$work/build"\n' +
               'cp $(location :%s_config) "$$work/build/.config"\n' % name +
               make + 'olddefconfig\n' +
               'check_fragments "$$work/build/.config" %s\n' % frags +
               make + ("-j1" if one_job else '-j"$$(nproc)"') +
               " %s\n" % make_target +
               "".join([
                   'cp "$$work/build/%s" $(location :%s.%s)\n' %
                   (outputs[k], name, k)
                   for k in keys
               ])),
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
        cmd = (env + _UNPACK.format(tarball = tarball) + _DEFANG +
               (setup + "\n" if setup else "") +
               # ld.so and readlink print real paths, and Bazel keeps a
               # repository's files wherever --repo_contents_cache says, not
               # under external/REPO; write each back under external/REPO so
               # that "declared" does not depend on that cache's location.
               'map=\n' +
               'for d in "$$exec_root"/external/*; do\n' +
               '  map="$$map"$$\'\\n\'"s|^$$(readlink -f "$$d")/|$$d/|"\n' +
               'done\n' +
               '{\n' +
               _SHEBANGS +
               'for tool in %s; do\n' % " ".join(_USED + extra_used) +
               '  echo "used $$tool $$(type -P "$$tool" || true)"\n' +
               'done\n' +
               '(IFS=:; for dir in $$PATH; do\n' +
               '  echo "$$(readlink -f "$$dir")/" |\n' +
               '    sed -e "$$map" -e "s|^|path |" -e "s|/$$||"\n' +
               'done)\n' +
               'for exe in clang ld.lld; do\n' +
               '  LD_DEBUG=libs "$$llvm/$$exe" --version 2>&1 >/dev/null |\n' +
               '    sed -n "s|.*calling init: \\(/.*\\)|\\1|p" |\n' +
               '    sed -e "$$map" -e "s|^|loaded $$exe |"\n' +
               'done\n' +
               'for tool in %s; do\n' % " ".join([t for t in _ABSENT if t not in extra_used]) +
               '  if command -v "$$tool" >/dev/null; then\n' +
               '    echo "absent $$tool found"\n' +
               '  else\n' +
               '    echo "absent $$tool absent"\n' +
               '  fi\n' +
               'done\n' +
               '} >$@\n'),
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
_PREPARE_ARGS = (
    'LLVM=1 HOSTCC=clang MAKE="$$tools/make" SHELL=/bin/bash ' +
    'CONFIG_SHELL=/bin/sh HOSTLDFLAGS=-static '
)

# What `make prepare` and the compiles also get: the options whose tools the
# headers and compile commands do not need.
_PREPARE_OFF = 'CONFIG_OBJTOOL= CONFIG_DEBUG_INFO_BTF= '

def _own(label):
    """The label of a target that this file names, from any module's package."""
    return str(Label(label))

def _linux_prepared_tree_run_impl(
        name,
        visibility,
        tarball,
        config,
        compile_files,
        cmd,
        outs,
        srcs,
        tools,
        tags,
        testonly):
    kbuild = _own("//third_party/debian:flex").removesuffix(":flex")
    clang = "@dcfs_llvm//:bin/clang"
    make = ('make -C "$$src" O="$$work/build" ARCH=x86_64 ' + _PREPARE_ARGS)
    prologue = (_ENV.replace("__KBUILD__", kbuild).replace(clang, _own(clang)) +
                _UNPACK.format(tarball = tarball) + _DEFANG)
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
        outs = outs,
        cmd = (prologue +
               'mkdir "$$work/build"\n' +
               'cp $(location %s) "$$work/build/.config"\n' % config +
               make + 'olddefconfig >"$$work/olddefconfig.log" 2>&1\n' +
               'diff "$$work/build/.config" $(location %s) >&2 || {\n' % config +
               '  echo "the config changed under olddefconfig" >&2; exit 1; }\n' +
               make + _PREPARE_OFF + '-j"$$(nproc)" prepare >"$$work/prepare.log" 2>&1 || {\n' +
               '  tail -40 "$$work/prepare.log" >&2; exit 1; }\n' +
               make + _PREPARE_OFF + 'V=1 %s >"$$work/compile.log" 2>&1 || {\n' % " ".join(compile_files) +
               '  tail -40 "$$work/compile.log" >&2; exit 1; }\n' +
               'cd "$$work/build"\n' +
               cmd),
        # No CPUs asked for: the parallel part is `make prepare`, 1 to 2 s,
        # and the analysis that follows ran twice as long on the 6 CPUs that
        # 4 compute units give as on the 3 an action gets by default
        # (306 s against 140 s, two runs each, 2026-12-23).
        tags = tags,
        testonly = testonly,
        tools = kbuild_tools +
                [_own(label) for label in _LLVM_TOOLS + llvm_binutils] + tools,
        visibility = visibility,
    )

# A symbolic macro, so that a package of another module can call it: Bazel asks
# whether a target that the macro names is visible to this package, not to the
# caller's (https://bazel.build/extending/macros), so the tools of the kernel
# build stay closed to every other package (KBUILD_USERS).
linux_prepared_tree_run = macro(
    implementation = _linux_prepared_tree_run_impl,
    doc = """Runs `cmd` in a kernel tree that is configured and prepared, not built.

    The tree is the x86-64 source of `tarball` with `config` as its .config
    (the action fails if `make olddefconfig` would change it, so the tree is
    what that kernel is built from), `make prepare` run, and `compile_files`
    compiled with `V=1` so that `$$work/compile.log` has the compile command
    that kbuild gives each. `cmd` runs in the build directory (`O=`), with
    `$$src` the source and `$$work` the scratch directory; it writes `outs`.
    The compiler is the pinned clang and the tools are the Debian tree's, as
    `linux_kernel`'s (the top of this file).
    """,
    attrs = {
        "cmd": attr.string(
            configurable = False,
            doc = "shell, as a genrule's cmd.",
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
        "outs": attr.output_list(
            doc = "the genrule's outputs, whose names start with the target's.",
            mandatory = True,
        ),
        "srcs": attr.label_list(
            configurable = False,
            doc = "what `cmd` reads.",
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
            doc = "what `cmd` runs.",
        ),
    },
)
