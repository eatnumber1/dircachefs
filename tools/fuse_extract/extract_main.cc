// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rows of one kernel (analysis.h):
//   fuse_extract --kernel=LABEL --root=SRC --excluded=FILE --compile-log=FILE
// `--root` is the kernel's source tree, `--excluded` the sources of its
// fs/fuse that its config does not build (inputs.h, `SplitUnits`), and
// `--compile-log` the output of `make V=1` of the files the config does
// build; run in the kernel's build directory, as the compile commands are
// relative to it. Every source of fs/fuse is analysed or excluded, and the
// engine gets all the analysed ones at once. The rows go to standard output,
// the facts about the run to standard error.
#include <fcntl.h>

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "clang/AST/ASTContext.h"
#include "clang/Frontend/ASTUnit.h"
#include "dcfs/fd.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Signals.h"
#include "tools/fuse_extract/analysis.h"
#include "tools/fuse_extract/inputs.h"
#include "tools/fuse_extract/survey.h"

namespace {

constexpr char kUsage[] =
    "usage: fuse_extract --kernel=LABEL --root=DIR --excluded=FILE "
    "--compile-log=FILE\n";

// The post-funnel stage the call-site rows leave unapplied (the fact check:
// dev.c's fuse_adjust_compat, called by the synchronous funnel only).
constexpr char kCompatStage[] = "fuse_adjust_compat";

// The consumers of a request's arguments the table says are modelled, with
// the model: dev.c's read of the arguments for /dev/fuse (the wire the
// guests' kernel_facts_fuse_requests_test observes).
absl::btree_map<std::string, std::string> Modelled() {
  return {{"fuse_dev_do_read", "wire:dev"}};
}

struct Flags {
  std::string kernel;
  std::string root;
  std::string excluded;
  std::string compile_log;
};

absl::StatusOr<Flags> ParseFlags(const std::vector<std::string> &arguments) {
  Flags flags;
  for (std::string_view argument : arguments) {
    auto value = [&](std::string_view name, std::string &into) {
      if (!absl::StartsWith(argument, name)) {
        return false;
      }
      into = std::string(argument.substr(name.size()));
      return true;
    };
    if (!value("--kernel=", flags.kernel) && !value("--root=", flags.root) &&
        !value("--excluded=", flags.excluded) &&
        !value("--compile-log=", flags.compile_log)) {
      return absl::InvalidArgumentError(absl::StrCat("unknown ", argument));
    }
  }
  if (flags.kernel.empty() || flags.root.empty() || flags.excluded.empty() ||
      flags.compile_log.empty()) {
    return absl::InvalidArgumentError("every flag is required");
  }
  return flags;
}

absl::StatusOr<std::string> ReadFile(const std::string &path) {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   dcfs::syscalls::open(path, O_RDONLY));
  return dcfs::ReadAll(fd);
}

// The `.c` files directly in `directory`, as `prefix/NAME`, sorted.
absl::StatusOr<std::vector<std::string>> ListSources(
    const std::string &directory, std::string_view prefix) {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor fd,
                   dcfs::syscalls::open(directory, O_RDONLY | O_DIRECTORY));
  std::vector<std::string> files;
  alignas(dcfs::syscalls::linux_dirent64) char buffer[32768];
  for (;;) {
    ASSIGN_OR_RETURN(ssize_t bytes,
                     dcfs::syscalls::getdents64(fd, buffer, sizeof buffer));
    if (bytes == 0) {
      break;
    }
    for (ssize_t at = 0; at < bytes;) {
      const auto *entry =
          reinterpret_cast<const dcfs::syscalls::linux_dirent64 *>(buffer + at);
      std::string_view name = entry->d_name;
      if (absl::EndsWith(name, ".c")) {
        files.push_back(absl::StrCat(prefix, "/", name));
      }
      at += entry->d_reclen;
    }
  }
  std::ranges::sort(files);
  return files;
}

// Whether LLVM's asserts are on in this program, in the code compiled here
// and in the LLVM libraries it links, each decided by NDEBUG at its own
// compile. The `-debug` option of Support/Debug.cpp exists only when that
// file was compiled without NDEBUG, so its presence says the library has its
// asserts. The table's rows are valid only if they are.
bool LlvmAssertionsAreOn() {
#ifdef NDEBUG
  return false;
#else
  return llvm::cl::getRegisteredOptions().contains("debug");
#endif
}

absl::StatusOr<std::vector<std::string>> Run(const Flags &flags) {
  ASSIGN_OR_RETURN(std::string log, ReadFile(flags.compile_log));
  ASSIGN_OR_RETURN(std::string excluded, ReadFile(flags.excluded));
  ASSIGN_OR_RETURN(std::vector<std::string> present,
                   ListSources(absl::StrCat(flags.root, "/fs/fuse"), "fs/fuse"));
  ASSIGN_OR_RETURN(dcfs::UnitSplit split,
                   dcfs::SplitUnits(present, dcfs::ListLines(excluded), log));
  absl::FPrintF(stderr, "assertions: %s\n",
                LlvmAssertionsAreOn() ? "on" : "off");
  absl::FPrintF(stderr, "units: %u analysed, %u excluded\n",
                split.analysed.size(), split.excluded.size());
  std::vector<std::unique_ptr<clang::ASTUnit>> units;
  std::vector<clang::ASTContext *> contexts;
  for (const std::string &file : split.analysed) {
    ASSIGN_OR_RETURN(std::vector<std::string> compile,
                     dcfs::CompileArguments(log, file));
    std::vector<std::string> arguments = {"-x", "c", "-w"};
    arguments.insert(arguments.end(), compile.begin(), compile.end());
    std::string path = absl::StrCat(flags.root, "/", file);
    ASSIGN_OR_RETURN(std::string code, ReadFile(path));
    ASSIGN_OR_RETURN(std::unique_ptr<clang::ASTUnit> unit,
                     dcfs::ParseUnit(code, arguments, path));
    contexts.push_back(&unit->getASTContext());
    units.push_back(std::move(unit));
  }
  std::vector<std::string> rows = dcfs::KernelRows(
      flags.kernel, contexts, flags.root, {.stages = {kCompatStage}});
  for (std::vector<std::string> more :
       {dcfs::ConsumerRows(flags.kernel, contexts, flags.root, Modelled()),
        dcfs::CompatRows(flags.kernel, contexts, flags.root, kCompatStage)}) {
    rows.insert(rows.end(), more.begin(), more.end());
  }
  std::ranges::sort(rows);
  return rows;
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  llvm::sys::PrintStackTraceOnErrorSignal(argv[0]);
  absl::StatusOr<Flags> flags =
      ParseFlags(std::vector<std::string>(argv + 1, argv + argc));
  if (!flags.ok()) {
    absl::FPrintF(stderr, "fuse_extract: %s\n%s", flags.status().ToString(),
                  kUsage);
    return 2;
  }
  absl::StatusOr<std::vector<std::string>> rows = Run(*flags);
  if (!rows.ok()) {
    absl::FPrintF(stderr, "fuse_extract: %s\n", rows.status().ToString());
    return 1;
  }
  for (const std::string &row : *rows) {
    absl::FPrintF(stdout, "%s\n", row);
  }
  return 0;
}
