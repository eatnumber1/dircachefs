#!/bin/bash
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Step 7.1b: nothing a C/C++ action takes from outside the Bazel workspace
# comes from the host but glibc's runtime (third_party/llvm/README.md).
# $1 is the probe tools/cc_toolchain_probe.txt, which the genrule of that name
# makes with the toolchain's $(CC): the include search list, where the C
# library files are found, which configuration file the compiler read, and
# the shared libraries the toolchain's processes load; the other arguments
# are the tools the probe must have run (tools/toolchain_probe.bzl). Its
# sections are headed `== name`. tools/toolchain_hermetic_self_check_test.sh
# runs this script over probes that must fail.
set -euo pipefail

probe=""
failed=0

fail() {
  echo "FAIL: $1" >&2
  failed=1
}

# The lines of section $1 of the probe.
section() {
  sed -n "/^== $1\$/,/^== /p" "${probe}" | sed '1d;$d'
}

# A path under one of the host's directories is the host's.
is_host_path() {
  [[ $1 == /usr/* || $1 == /lib/* || $1 == /lib64/* || $1 == /opt/* ||
    $1 == /etc/* ]]
}

check_includes() {
  local include_dirs dir
  include_dirs=$(section include | sed -n 's/^ //p')
  [[ -n ${include_dirs} ]] || fail "no include search list in the probe"
  while IFS= read -r dir; do
    if [[ -n ${dir} ]] && is_host_path "${dir}"; then
      fail "the include search list has the host's ${dir}"
    fi
  done <<<"${include_dirs}"
}

check_files() {
  local name path
  # -print-file-name prints the bare name when the file is not found.
  while IFS== read -r name path; do
    [[ -n ${name} ]] || continue
    if [[ ${path} != */sysroot/* ]]; then
      fail "${name} is not found in the sysroot: ${path}"
    fi
  done < <(section files)
}

# Exactly one configuration file, the repository's: a host's /etc/clang* file
# would change what every compile does.
check_config() {
  local configs
  configs=$(section config)
  if [[ $(wc -l <<<"${configs}") -ne 1 || ${configs} != */bin/clang.cfg ]] ||
    is_host_path "${configs}"; then
    fail "the compiler read ${configs:-no configuration file}, not only" \
      "the repository's bin/clang.cfg"
  fi
}

# Where the probe ran: the exec root ($PWD) and the real directory of
# @dcfs_llvm there. The loader prints a library's path as the RUNPATH gives it:
# `external/...` relative to the exec root when $ORIGIN came from the path the
# program was started with, and an absolute one when it came from
# /proc/self/exe, which resolves the symlinks of a local sandbox into the
# output base (the repository's real directory) and shows the executor's
# exec root remotely. An absolute path is the repository's own only under one
# of these two prefixes, never because it contains the component somewhere.
exec_root=""
repo_dir=""

is_own_lib() {
  local prefix rest
  [[ $1 =~ ^external/\+llvm_distribution\+dcfs_llvm/(bin/\.\./)?lib/[^/]+$ ]] &&
    return 0
  for prefix in "${exec_root}/external/+llvm_distribution+dcfs_llvm" \
    "${repo_dir}"; do
    [[ $1 == "${prefix}/"* ]] || continue
    rest=${1#"${prefix}/"}
    [[ ${rest} =~ ^(bin/\.\./)?lib/[^/]+$ ]] && return 0
  done
  return 1
}

# A program of the toolchain: under external/ of the exec root, or of the
# repository's real directory.
is_toolchain_path() {
  [[ $1 == external/* || $1 == "${exec_root}/external/"* ||
    $1 == "${repo_dir}/"* ]]
}

# `calling init: <path>` is ld.so's LD_DEBUG=libs line for each library it
# initializes, for the processes of the link step and of the tools (the
# probe's filter drops only the wrapper's shell). Every library is one of
# glibc's, from the image's library directories, or one of the repository's
# own lib/ of @dcfs_llvm (the RUNPATHs of its binaries): a path anywhere else,
# or one that is neither absolute nor under external/, fails.
check_loaded() {
  local glibc line path
  exec_root=$(section roots | sed -n 's/^exec_root=//p')
  repo_dir=$(section roots | sed -n 's/^repo=//p')
  [[ -n ${exec_root} && -n ${repo_dir} ]] ||
    fail "the probe does not say where it ran"
  glibc='^(/usr)?/lib(64|/x86_64-linux-gnu)?/(ld-linux-x86-64|lib(c|m|dl'
  glibc+='|pthread|rt|resolv|util))\.so\.[0-9]+$'
  while IFS= read -r line; do
    path=${line#*calling init: }
    if [[ ${path} =~ ${glibc} ]] || is_own_lib "${path}"; then
      continue
    fi
    fail "the compiler or linker loads ${path}, neither glibc's nor" \
      "the repository's lib/"
  done < <({ section linker; section loaded; } | grep 'calling init:' || true)
  if ! section link | grep -q '^LINK-OK$'; then
    fail "the probe program did not link: $(section link | tail -3)"
  fi
}

# The linker of the link step is a recorded process of the toolchain, not
# one clang found on the image's PATH.
check_linker() {
  local programs path
  programs=$(section linker | sed -n 's/.*initialize program: //p')
  if ! grep -q '/ld[.]lld$' <<<"${programs}"; then
    fail "no record of the linker of the link step"
  fi
  while IFS= read -r path; do
    [[ ${path} == */ld.lld ]] || continue
    is_toolchain_path "${path}" ||
      fail "the link step ran ${path}, not the toolchain's linker"
  done <<<"${programs}"
}

# Every tool the probe runs (the arguments after the probe) has a record: it
# exited 0 and the filtered LD_DEBUG output has its `initialize program:`
# line. Without this a tool that did not start, or a filter that stopped
# matching, would leave nothing for check_loaded to judge.
check_tools() {
  local tool loaded runs
  # Not `section ... | grep -q`: grep's early exit would end the pipeline with
  # SIGPIPE, which `pipefail` makes a failure.
  loaded=$({ section linker; section loaded; })
  runs=$(section tools)
  for tool in "$@"; do
    if ! grep -qx "${tool} rc=0" <<<"${runs}"; then
      fail "${tool} did not run: $(grep "^${tool} " <<<"${runs}" || true)"
    fi
    if ! grep -Eq "initialize program: .*/${tool//./[.]}\$" <<<"${loaded}"; then
      fail "no LD_DEBUG record of ${tool} in the probe"
    fi
  done
}

# The programs the probe's own shell commands run under LD_DEBUG=libs: the
# toolchains_llvm wrapper is a bash script and runs a few coreutils, the host's
# by design. By their resolved paths (what ld.so prints after `initialize
# program:`); every other process is judged.
WRAPPER_PROGRAMS='/(usr/)?bin/(bash|sh|dirname|mktemp|realpath|rm)'

# The probe's filter (--filter): ld.so's LD_DEBUG=libs output on stdin, the
# lines of every process but the wrapper's on stdout. ld.so's lines start with
# the pid, and a process's `initialize program:` line names its program. A
# process is dropped only by its program, listed above: a program the
# toolchain itself starts from the image (clang's link resolving `ld.lld`
# through PATH to /usr/bin/ld.lld) stays and is judged. The checker requires
# the linker of the link step to be the toolchain's (check_linker).
# toolchain_hermetic_self_check_test runs this over a recorded sample.
filter_toolchain_processes() {
  local text pids re
  text=$(cat)
  [[ -n ${text} ]] || return 0
  re="^ *([0-9]+):[[:space:]]+initialize program: ${WRAPPER_PROGRAMS}\$"
  pids=$(sed -n -E "s#${re}#\\1#p" <<<"${text}" | sort -u | paste -sd'|')
  if [[ -z ${pids} ]]; then
    printf '%s\n' "${text}"
    return 0
  fi
  grep -vE "^ *(${pids}):" <<<"${text}" || true
}

# --declared RUNTIME NAME=FILE...: RUNTIME is the labels of @dcfs_llvm's
# runtime_libs, each FILE the labels a file set of the toolchain reaches
# (//tools:toolchain_files_*, genquery outputs). The probe cannot show that
# the archiver's or strip's own file set has the libraries: a genrule takes
# the toolchain's all_files, which holds them through the linker's.
check_declared() {
  local libs arg file missing
  libs=$(grep ':lib/' "$1" || true)
  [[ -n ${libs} ]] || fail "no library among the labels of $1"
  shift
  for arg in "$@"; do
    file=${arg#*=}
    missing=$(comm -23 <(sort <<<"${libs}") <(sort "${file}"))
    if [[ -n ${missing} ]]; then
      fail "the file set ${arg%%=*} lacks ${missing//$'\n'/ }"
    fi
  done
}

main() {
  case ${1:-} in
    --filter)
      filter_toolchain_processes
      return 0
      ;;
    --declared)
      shift
      check_declared "$@"
      return "${failed}"
      ;;
  esac
  probe=$1
  shift
  check_includes
  check_files
  check_config
  check_tools "$@"
  check_loaded
  check_linker
  return "${failed}"
}

main "$@"
