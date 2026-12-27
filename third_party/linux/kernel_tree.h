// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the actions of linux.bzl do with a kernel's source: unpack it, write its
// configuration, build it, record what the build may reach, or run a program
// over the prepared tree. Every program they run is on a PATH of declared
// inputs.
#ifndef DCFS_THIRD_PARTY_LINUX_KERNEL_TREE_H_
#define DCFS_THIRD_PARTY_LINUX_KERNEL_TREE_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The command line of an action. A file is named from the action's directory.
struct KernelAction {
  std::string mode;     // "config", "build", "toolenv" or "run"
  std::string tarball;  // linux-RELEASE.tar.xz
  // A program of the directory of the pinned clang and one of the directory of
  // the wrappers of the Debian tools. The PATH is those two.
  std::string clang;
  std::string wrapper;
  // The Debian tree whose libelf, zlib and zstd the host programs of an x86-64
  // kernel link, and qemu/eu_search.c; empty for a kernel that has no such.
  std::string library_tree;
  std::string eu_search;
  // Of every make, with {tools} and {work} for the directories.
  std::vector<std::string> make_args;
  // What is done to the unpacked source, in this order: a tar(1) archive
  // unpacked over it, patches by patch -p1, files put into it
  // (PATH_IN_THE_SOURCE=FILE), and files edited by a sed(1) expression that
  // must change them (PATH_IN_THE_SOURCE=EXPRESSION).
  std::string overlay;
  std::vector<std::string> patches;
  std::vector<std::string> added;
  std::vector<std::string> edits;
  std::string base;                    // the target that writes a .config
  std::vector<std::string> fragments;  // merged over it, or held to it
  std::string config;                  // the .config to build with
  std::vector<std::string> targets;    // what make builds
  std::string jobs;                    // of make; one for each CPU if empty
  std::vector<std::string> outputs;    // PATH_IN_THE_BUILD=FILE
  std::vector<std::string> used;       // tools to look for on the PATH
  std::vector<std::string> absent;     // tools that must not be there
  // The program of run and its arguments, with {root} for the action's
  // directory, {src} and {work}. It starts in the build's directory, finds
  // what make said of the targets in {work}/compile.log, and its standard
  // output is the action's.
  std::vector<std::string> command;
};

// Reads MODE --NAME=VALUE... [-- PROGRAM ARG...]. A flag of a list is given
// once for each of its elements.
absl::StatusOr<KernelAction> ParseKernelAction(
    std::span<const std::string> arguments);

// Runs `action`. "toolenv" prints what the PATH of the others reaches: "shebang
// #!LINE FILE" for each script the kernel could execute, "used TOOL PATH",
// "path DIRECTORY", "loaded PROGRAM OBJECT" for clang and ld.lld, and "absent
// TOOL found" or "absent TOOL absent".
absl::Status RunKernelAction(const KernelAction &action);

// Whether an executable file that starts with the line `line` may stay so. The
// kernel runs a script by the interpreter its `#!` names, and an absolute path
// there is the machine's own program and not one of the PATH. env looks on the
// PATH, and the two shells are the machine's in any case.
bool MayStayExecutable(std::string_view line);

}  // namespace dcfs

#endif  // DCFS_THIRD_PARTY_LINUX_KERNEL_TREE_H_
