// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Nothing a C/C++ action takes from outside the Bazel workspace
// comes from the host but glibc's runtime (third_party/llvm/README.md).
#ifndef DCFS_TOOLS_TOOLCHAIN_HERMETIC_H_
#define DCFS_TOOLS_TOOLCHAIN_HERMETIC_H_

#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"

namespace dcfs::toolchain {

// What tools/cc_toolchain_probe.txt, which the genrule of that name makes with
// the toolchain's $(CC), says against the hermetic toolchain, one sentence per
// finding; empty if it is hermetic. The probe has the include search list, the
// places the C library files are found, the configuration file the compiler
// read and the shared libraries the toolchain's processes load, in sections
// headed `== name`. `tools` are the tools the probe must have run
// (tools/toolchain_probe.bzl).
std::vector<std::string> CheckProbe(std::string_view probe,
                                    std::span<const std::string> tools);

// `runtime_labels` is the labels of @dcfs_llvm's runtime_libs and each
// (name, labels) of `file_sets` the labels a file set of the toolchain reaches
// (//tools:toolchain_files_*, genquery outputs). One finding per file set
// that lacks a library. The probe cannot show that the archiver's or strip's
// own file set has the libraries: a genrule takes the toolchain's all_files,
// which holds them through the linker's.
std::vector<std::string> CheckDeclared(
    std::string_view runtime_labels,
    std::span<const std::pair<std::string, std::string>> file_sets);

// The probe's filter: ld.so's LD_DEBUG=libs output without the lines of the
// processes of the probe's own shell commands (the toolchains_llvm wrapper is
// a bash script and runs a few coreutils, the host's by design). A process is
// dropped only by its program, named on its `initialize program:` line: a
// program the toolchain itself starts from the image (clang's link resolving
// `ld.lld` through PATH to /usr/bin/ld.lld) stays and is judged.
std::string FilterToolchainProcesses(std::string_view ld_debug);

// `filtered` (FilterToolchainProcesses' output) with a line `real: PATH` after
// each `calling init:` and `initialize program:` line: `resolve` of the path
// the line names, the path with its symlinks resolved, or `real: ` alone if
// it does not resolve. The checker judges where a file is by this path, not
// by the path the loader printed, which differs between a local sandbox, an
// output base and a remote executor.
std::string AddRealPaths(
    std::string_view filtered,
    absl::FunctionRef<std::string(std::string_view)> resolve);

// The environment variable `name`, or "" if it is not set.
std::string EnvOrEmpty(std::string_view name);

// The whole contents of the file at `path` (empty if it cannot be read).
std::string ReadFileOrEmpty(std::string_view path);

}  // namespace dcfs::toolchain

#endif  // DCFS_TOOLS_TOOLCHAIN_HERMETIC_H_
