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

The build runs on the executor's own gcc, binutils, make, perl, xz, tar and
coreutils (README.md, "User-Mode Linux"), but only those in `_HOST_TOOLS`:
the action's PATH is the wrappers directory of @alpine_kbuild (flex, bison,
bc and m4, which the executors' image lacks; one executable per tool, named
for it) and a directory of links to exactly those host tools. Any other host
tool is "not found", which `:NAME_toolenv` (a testonly target) records.
"""

# Every action starts here: a scratch directory, the pinned build identity
# and the PATH of the Alpine tools. `$(execpath ...)` of a wrapper is
# external/<repo>/wrappers/<tool>; the wrappers find their tree from their own
# path, so the directory itself goes on PATH, not copies of its files.
_ENV = """
set -eu
exec_root=$$PWD
work=$$(mktemp -d)
trap 'rm -rf "$$work"' EXIT
export KBUILD_BUILD_TIMESTAMP='Thu Jan  1 00:00:00 UTC 1970'
export KBUILD_BUILD_USER=dcfs KBUILD_BUILD_HOST=dcfs KBUILD_BUILD_VERSION=1
tools=$$exec_root/$$(dirname $(execpath @alpine_kbuild//:flex))
mkdir "$$work/hostbin"
"$$exec_root/$(execpath :uml_host_links)" "$$work/hostbin" __HOSTS__
export PATH="$$tools:$$work/hostbin" M4="$$tools/m4"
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
make -s -C "$$src" O="$$work/build" ARCH=um defconfig
"$$src/scripts/kconfig/merge_config.sh" -m -O "$$work/build" \
    "$$work/build/.config" __FRAGMENTS__ >/dev/null
make -s -C "$$src" O="$$work/build" ARCH=um olddefconfig
check_fragments "$$work/build/.config" __FRAGMENTS__
"""

# The host's tools the build uses, measured on a remote build (2026-12-13)
# with a logging stub in front of every executable of the image's /usr/bin
# and /bin, in both actions. Each is linked into the PATH directory of the
# action, which holds nothing else of the host (uml_host_links.cc fails the
# action when one is missing). Kept out on purpose, the build runs them and
# gets "not found": git (scripts/setlocalversion, in a tree with no
# repository: the answer is fixed) and python3 (a Kconfig probe of
# drivers/gpu/drm/msm/Kconfig for a symbol UML cannot have). The compiler's
# own helpers (cc1, collect2) are found by gcc by its path, not by PATH.
_HOST_TOOLS = [
    "ar", "as", "awk", "basename", "bash", "cat", "chmod", "cmp", "cp", "cut",
    "date", "dirname", "env", "expr", "find", "gcc", "getconf", "grep",
    "gzip", "head", "ld", "ln", "ls", "make", "mkdir", "mktemp", "mv", "nm",
    "nproc", "objcopy", "perl", "readlink", "rm", "sed", "sh", "sha1sum",
    "sort", "tail", "tar", "touch", "tr", "uname", "uniq", "wc", "xargs",
    "xz",
]

# The tools the kernel build runs: each must resolve to a declared input of
# the action (a path under external/), never to the executor image's.
_USED = [
    "ar", "as", "awk", "basename", "cat", "chmod", "clang", "cmp", "cp", "cut",
    "date", "dirname", "env", "expr", "find", "flex", "getconf", "grep",
    "gzip", "head", "ld", "ln", "ls", "make", "mkdir", "mktemp", "mv", "nm",
    "nproc", "objcopy", "perl", "readlink", "rm", "sed", "sha1sum", "sort",
    "tail", "tar", "touch", "tr", "uname", "uniq", "wc", "xargs", "xz",
]

# Tools of the executor's image that no kernel action may reach. Each is one
# the 6.18 build adapts to silently, or one that would make the bytes depend
# on the image: binutils and compilers beside the one declared (cc, c++, g++,
# ld.bfd, ld.gold, objdump, readelf, strip, ranlib; clang and ld.lld, which
# LLVM=1 would pick); pahole (init/Kconfig PAHOLE_VERSION gates the BTF
# options); rustc and bindgen (scripts/Kconfig.include, rustc-availability
# probes: UML selects HAVE_RUST); git (scripts/setlocalversion appends its
# state to the release); python3 (drivers/gpu/drm/msm/Kconfig probes
# `import lxml`: a symbol UML cannot have, kept out so the answer is fixed).
_ABSENT = [
    "bindgen", "c++", "cc", "clang", "g++", "git", "ld.bfd", "ld.gold",
    "ld.lld", "objdump", "pahole", "python3", "ranlib", "readelf", "rustc",
    "strip",
]

def uml_kernel(name, tarball, config_fragments, visibility = None):
    """Builds the `linux` executable of one UML configuration.

    Args:
      name: the target of the executable (`:NAME_config` is its .config).
      tarball: label of the kernel.org tar.xz release.
      config_fragments: labels of the Kconfig fragments merged over the
        ARCH=um defconfig. No option is set by two of them.
      visibility: of both targets.
    """
    # The environment of every action: what its PATH reaches is exactly the
    # Alpine directory and the links to _HOST_TOOLS.
    env = _ENV.replace("__HOSTS__", " ".join(_HOST_TOOLS))
    prologue = env + _UNPACK.format(tarball = tarball)
    tools = [
        ":uml_host_links",
        "@alpine_kbuild//:bc",
        "@alpine_kbuild//:bison",
        "@alpine_kbuild//:flex",
        "@alpine_kbuild//:m4",
    ]
    # A genrule's tools bring no runfiles: the wrappers' tree goes in as inputs.
    kbuild_root = "@alpine_kbuild//:root"
    fragments = " ".join(["$(location %s)" % f for f in config_fragments])
    native.genrule(
        name = name + "_config",
        srcs = [tarball, kbuild_root] + config_fragments,
        outs = [name + ".config"],
        cmd = (prologue + _CHECK +
               _CONFIGURE.replace("__FRAGMENTS__", fragments) +
               'cp "$$work/build/.config" $@\n'),
        tools = tools,
        visibility = visibility,
    )
    native.genrule(
        name = name,
        srcs = [tarball, kbuild_root, ":" + name + "_config"] +
               config_fragments,
        outs = [name + ".linux"],
        cmd = (prologue + _CHECK +
               'mkdir "$$work/build"\n' +
               'cp $(location :%s_config) "$$work/build/.config"\n' % name +
               'make -s -C "$$src" O="$$work/build" ARCH=um olddefconfig\n' +
               'check_fragments "$$work/build/.config" %s\n' % fragments +
               'make -s -C "$$src" O="$$work/build" ARCH=um ' +
               '-j"$$(nproc)" linux\n' +
               'cp "$$work/build/linux" $@\n'),
        # The kernel's make is parallel: ask the executor for the cores.
        exec_properties = {"EstimatedCPU": "16"},
        tools = tools,
        visibility = visibility,
    )

    # What the actions' PATH reaches (the environment of every action above,
    # no unpacking), for :uml_toolenv_test: for each tool of the executor's
    # image that a kernel build must not depend on, whether it is found.
    native.genrule(
        name = name + "_toolenv",
        testonly = 1,
        srcs = [kbuild_root],
        outs = [name + ".toolenv"],
        cmd = (env +
               '{\n' +
               'for tool in %s; do\n' % " ".join(_USED) +
               '  echo "used $$tool $$(readlink -f "$$(command -v "$$tool")" ||\n' +
               '      true)"\n' +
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
