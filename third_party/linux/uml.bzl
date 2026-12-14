# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""uml_kernel: a User-Mode Linux kernel built from a pinned kernel.org release.

`uml_kernel(name, tarball, config_fragments)` defines two targets:

- `:NAME_config`, the kernel's `.config`: ARCH=um's defconfig with the
  fragments merged over it, then `make olddefconfig`. The action fails when
  Kconfig dropped or changed an option a fragment sets, so a fragment never
  asks for something it does not get. Build this target alone to try a
  fragment (minutes less than the kernel).
- `:NAME`, the `linux` executable of that configuration.

A second kernel (another release, another fragment list) is one more call.

The build runs only declared tools: the repository's pinned clang compiles
it (`CC=clang`, @dcfs_llvm, against its glibc sysroot), and GNU ld, make,
perl, tar, xz, binutils, coreutils and the rest are Alpine's
(@alpine_kbuild, run through musl's loader). The action's PATH is the pinned
clang's directory and the wrappers directory of @alpine_kbuild (one
executable per tool, named for it), so a tool of the executor image is "not
found"; `:NAME_toolenv` (a testonly target) records where each tool of
`_USED` resolves. What stays the host's is /bin/bash and /bin/sh (the
genrule's shell and make's), the kernel and its dynamic loader and glibc.
"""

# Every action starts here: the PATH (the pinned clang's directory, then the
# wrappers of the Alpine tools: `$(execpath ...)` of a wrapper is
# external/<repo>/wrappers/<tool>; the wrappers find their tree from their own
# path, so the directory itself goes on PATH), a scratch directory and the
# pinned build identity.
_ENV = """
set -eu
exec_root=$$PWD
flex=$(execpath @alpine_kbuild//:flex)
clang=$(execpath @dcfs_llvm//:bin/clang)
tools=$$exec_root/$${flex%/*}
llvm=$$exec_root/$${clang%/*}
export PATH="$$llvm:$$tools" M4="$$tools/m4"
work=$$(mktemp -d)
trap 'rm -rf "$$work"' EXIT
export KBUILD_BUILD_TIMESTAMP='Thu Jan  1 00:00:00 UTC 1970'
export KBUILD_BUILD_USER=dcfs KBUILD_BUILD_HOST=dcfs KBUILD_BUILD_VERSION=1
export BISON_PKGDATADIR="$$tools/../root/usr/share/bison"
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
      echo "uml_kernel: $$fragment does not end in a newline" >&2
      bad=1
    fi
    while IFS= read -r line || [ -n "$$line" ]; do
      case "$$line" in
        '# CONFIG_'*' is not set')
          name=$${line#"# "}
          name=$${name% is not set}
          printf '%s %s\\n' "$$name" "$$fragment" >>"$$symbols"
          if ! grep -qxF -- "$$line" "$$config"; then
            echo "uml_kernel: $$fragment: \"$$line\" is not in the config:" \
                "the symbol is set, or does not exist or has unmet" \
                "dependencies (then Kconfig omits the line: drop it)" >&2
            bad=1
          fi ;;
        '# CONFIG_'*)
          echo "uml_kernel: $$fragment: malformed, want exactly" \
              "'# CONFIG_NAME is not set': $$line" >&2
          bad=1 ;;
        '#'*)
          # A near-miss of a not-set line ('#CONFIG_X is not set', two spaces)
          # would enforce nothing: only a plain comment may start with '#'.
          if printf '%s\\n' "$$line" | grep -Eq '^#[[:space:]]*CONFIG_'; then
            echo "uml_kernel: $$fragment: malformed, want exactly" \
                "'# CONFIG_NAME is not set': $$line" >&2
            bad=1
          fi ;;
        '') ;;
        CONFIG_*=*)
          name=$${line%%=*}
          printf '%s %s\\n' "$$name" "$$fragment" >>"$$symbols"
          if ! grep -qxF -- "$$line" "$$config"; then
            echo "uml_kernel: $$fragment: $$line is not in the config" \
                "(Kconfig dropped or changed it)" >&2
            bad=1
          fi ;;
        *)
          echo "uml_kernel: $$fragment: not an option line: $$line" >&2
          bad=1 ;;
      esac
    done <"$$fragment"
  done
  for name in $$(cut -d' ' -f1 "$$symbols" | sort | uniq -d); do
    echo "uml_kernel: $$name is set by more than one fragment:" \
        "$$(grep "^$$name " "$$symbols" | cut -d' ' -f2 | tr '\\n' ' ')" >&2
    bad=1
  done
  test "$$bad" = 0
}
"""

# defconfig, the fragments, olddefconfig, then the check.
_CONFIGURE = """
__MAKE__defconfig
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
_MAKE = ('make -s -C "$$src" O="$$work/build" ARCH=um LD="$$tools/ld" ' +
         'HOSTCC=clang MAKE="$$tools/make" SHELL=/bin/bash ' +
         'CONFIG_SHELL=/bin/sh ' +
         'CC="clang --start-no-unused-arguments --ld-path=$$tools/ld ' +
         '--end-no-unused-arguments" HOSTLDFLAGS=-static ' +
         'KCFLAGS=-momit-leaf-frame-pointer ')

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

# The Alpine wrappers the actions' tools are (the `tools` of alpine_kbuild in
# MODULE.bazel; a wrapper is a `:NAME` target). Those of _USED but clang.
_ALPINE_TOOLS = [t for t in _USED if t != "clang"] + ["bc", "bison", "m4"]

# Tools of the executor's image that no kernel action may reach. Each is one
# the 6.18 build adapts to silently, or one that would make the bytes depend
# on the image: binutils and compilers beside the ones declared (cc, c++, g++,
# ld.bfd, ld.gold, objdump, readelf, strip, ranlib); pahole (init/Kconfig
# PAHOLE_VERSION gates the BTF options); rustc and bindgen
# (scripts/Kconfig.include, availability probes: UML selects HAVE_RUST); git (scripts/setlocalversion appends its
# state to the release); python3 (drivers/gpu/drm/msm/Kconfig probes
# `import lxml`: a symbol UML cannot have, kept out so the answer is fixed).
_ABSENT = [
    "bindgen", "c++", "cc", "g++", "git", "ld.bfd", "ld.gold", "objdump",
    "pahole", "python3", "ranlib", "readelf", "rustc", "strip",
]

def uml_kernel(
        name,
        tarball,
        config_fragments,
        patches = [],
        visibility = None):
    """Builds the `linux` executable of one UML configuration.

    Args:
      name: the target of the executable (`:NAME_config` is its .config;
        `:NAME_stub_exe` is the stub executable the build embeds in it).
      tarball: label of the kernel.org tar.xz release.
      config_fragments: labels of the Kconfig fragments merged over the
        ARCH=um defconfig. No option is set by two of them.
      patches: labels of patches (`patch -p1`, from the source's root) applied
        to the unpacked source before the build, in this order.
      visibility: of both targets.
    """
    # The environment of every action: what its PATH reaches is exactly the
    # pinned clang's directory and the Alpine wrappers.
    env = _ENV
    prologue = env + _UNPACK.format(tarball = tarball)
    tools = _LLVM_TOOLS + ["@alpine_kbuild//:%s" % t for t in _ALPINE_TOOLS]
    llvm_inputs = _LLVM_LIBS + _LLVM_DATA
    # A genrule's tools bring no runfiles: the wrappers' tree goes in as inputs.
    kbuild_root = "@alpine_kbuild//:root"
    fragments = " ".join(["$(location %s)" % f for f in config_fragments])
    native.genrule(
        name = name + "_config",
        srcs = [tarball, kbuild_root] + llvm_inputs + config_fragments,
        outs = [name + ".config"],
        cmd = (prologue + _CHECK +
               _CONFIGURE.replace("__MAKE__", _MAKE).replace(
                   "__FRAGMENTS__",
                   fragments,
               ) +
               'cp "$$work/build/.config" $@\n'),
        tools = tools,
        visibility = visibility,
    )
    native.genrule(
        name = name + "_build",
        srcs = [tarball, kbuild_root, ":" + name + "_config"] +
               llvm_inputs + config_fragments + patches,
        outs = [name + ".linux", name + ".stub_exe"],
        cmd = (prologue + _CHECK +
               "".join([
                   'patch -p1 -d "$$src" -i "$$exec_root/$(location %s)"\n' % p
                   for p in patches
               ]) +
               'mkdir "$$work/build"\n' +
               'cp $(location :%s_config) "$$work/build/.config"\n' % name +
               _MAKE + 'olddefconfig\n' +
               'check_fragments "$$work/build/.config" %s\n' % fragments +
               _MAKE + '-j"$$(nproc)" linux\n' +
               'cp "$$work/build/linux" $(location :%s.linux)\n' % name +
               'cp "$$work/build/arch/um/kernel/skas/stub_exe" ' +
               '$(location :%s.stub_exe)\n' % name),
        # The kernel's make is parallel: ask the executor for the cores.
        exec_properties = {"EstimatedCPU": "16"},
        tools = tools,
        visibility = visibility,
    )
    native.filegroup(
        name = name,
        srcs = [":" + name + ".linux"],
        visibility = visibility,
    )
    native.filegroup(
        name = name + "_stub_exe",
        srcs = [":" + name + ".stub_exe"],
        testonly = 1,
        visibility = visibility,
    )

    # What the actions' PATH reaches (the environment of every action above,
    # no unpacking), for :uml_toolenv_test: for each tool of the executor's
    # image that a kernel build must not depend on, whether it is found.
    native.genrule(
        name = name + "_toolenv",
        testonly = 1,
        srcs = [kbuild_root] + llvm_inputs,
        outs = [name + ".toolenv"],
        cmd = (env +
               '{\n' +
               'for tool in %s; do\n' % " ".join(_USED) +
               '  echo "used $$tool $$(readlink -f ' +
               '"$$(type -P "$$tool")" || true)"\n' +
               'done\n' +
               '(IFS=:; for dir in $$PATH; do\n' +
               '  echo "path $$(readlink -f "$$dir")"\n' +
               'done)\n' +
               'for exe in clang ld.lld; do\n' +
               '  LD_DEBUG=libs "$$llvm/$$exe" --version 2>&1 >/dev/null |\n' +
               '    sed -n "s|.*calling init: \\(/.*\\)|loaded $$exe \\1|p"\n' +
               'done\n' +
               'for tool in %s; do\n' % " ".join(_ABSENT) +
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
