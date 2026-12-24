// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rows of one kernel (analysis.h):
//   fuse_extract --kernel=LABEL --root=SRC --excluded=FILE --compile-log=FILE
//       --synchronous=FUNCTION
// `--excluded` lists the fs/fuse sources the config does not build (inputs.h),
// `--compile-log` is `make V=1`'s output for the rest, `--synchronous` the
// funnel member that waits for the reply (analysis.h). Run in the kernel's
// build directory. Rows to standard output, facts to standard error.
#include <algorithm>
#include <cstddef>
#include <memory>
#include <span>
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
#include "absl/strings/strip.h"
#include "clang/AST/ASTContext.h"
#include "clang/Frontend/ASTUnit.h"
#include "dcfs/span_of.h"
#include "dcfs/testonly/files.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/Signals.h"
#include "tools/fuse_extract/analysis.h"
#include "tools/fuse_extract/inputs.h"
#include "tools/fuse_extract/opcodes.h"
#include "tools/fuse_extract/survey.h"
#include "tools/fuse_extract/table.h"

namespace {

constexpr char kUsage[] =
    "usage: fuse_extract --kernel=LABEL --root=DIR --excluded=FILE "
    "--compile-log=FILE --synchronous=FUNCTION\n";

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
  // The funnel member of this kernel that waits for the reply (analysis.h,
  // SliceOptions::synchronous): there is no default.
  std::string synchronous;
};

absl::StatusOr<Flags> ParseFlags(const std::vector<std::string> &arguments) {
  Flags flags;
  for (std::string_view argument : arguments) {
    auto value = [&](std::string_view name, std::string &into) {
      std::string_view rest = argument;
      if (!absl::ConsumePrefix(&rest, name)) {
        return false;
      }
      into = std::string(rest);
      return true;
    };
    if (!value("--kernel=", flags.kernel) && !value("--root=", flags.root) &&
        !value("--excluded=", flags.excluded) &&
        !value("--compile-log=", flags.compile_log) &&
        !value("--synchronous=", flags.synchronous)) {
      return absl::InvalidArgumentError(absl::StrCat("unknown ", argument));
    }
  }
  if (flags.kernel.empty() || flags.root.empty() || flags.excluded.empty() ||
      flags.compile_log.empty() || flags.synchronous.empty()) {
    return absl::InvalidArgumentError("every flag is required");
  }
  return flags;
}

// The `.c` files directly in `directory`, as `prefix/NAME`, sorted.
absl::StatusOr<std::vector<std::string>> ListSources(
    const std::string &directory, std::string_view prefix) {
  ASSIGN_OR_RETURN(std::vector<std::string> names,
                   dcfs::ListDirectory(directory));
  std::vector<std::string> files;
  for (const std::string &name : names) {
    if (absl::EndsWith(name, ".c")) {
      files.push_back(absl::StrCat(prefix, "/", name));
    }
  }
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
  ASSIGN_OR_RETURN(std::string log, dcfs::ReadFileToString(flags.compile_log));
  ASSIGN_OR_RETURN(std::string excluded,
                   dcfs::ReadFileToString(flags.excluded));
  ASSIGN_OR_RETURN(
      std::vector<std::string> present,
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
    std::vector<std::string> arguments = {"-x", "c"};
    arguments.insert(arguments.end(), compile.begin(), compile.end());
    std::string path = absl::StrCat(flags.root, "/", file);
    ASSIGN_OR_RETURN(std::string code, dcfs::ReadFileToString(path));
    ASSIGN_OR_RETURN(std::unique_ptr<clang::ASTUnit> unit,
                     dcfs::ParseUnit(code, arguments, path));
    contexts.push_back(&unit->getASTContext());
    units.push_back(std::move(unit));
  }
  ASSIGN_OR_RETURN(std::vector<std::string> rows,
                   dcfs::KernelRows(flags.kernel, contexts, flags.root,
                                    {.stages = {kCompatStage},
                                     .synchronous = {flags.synchronous}}));
  for (std::vector<std::string> more :
       {dcfs::ConsumerRows(flags.kernel, contexts, flags.root, Modelled()),
        dcfs::CompatRows(flags.kernel, contexts, flags.root, kCompatStage),
        dcfs::HandBuiltRows(flags.kernel, contexts, flags.root)}) {
    rows.insert(rows.end(), more.begin(), more.end());
  }
  // The incomplete row and the opcode rows are both made from the rows so
  // far, so that they agree.
  ASSIGN_OR_RETURN(std::vector<dcfs::Opcode> declared,
                   dcfs::DeclaredOpcodes(flags.kernel, contexts));
  ASSIGN_OR_RETURN(std::vector<std::string> opcode_rows,
                   dcfs::OpRows(flags.kernel, declared, rows));
  ASSIGN_OR_RETURN(std::string incomplete,
                   dcfs::IncompleteRow(flags.kernel, rows));
  rows.push_back(std::move(incomplete));
  rows.insert(rows.end(), opcode_rows.begin(), opcode_rows.end());
  std::ranges::sort(rows);
  return rows;
}

}  // namespace

int main(int argc, char **argv) {
  llvm::sys::PrintStackTraceOnErrorSignal(argv[0]);
  std::span<char *> args = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::span<char *> rest = args.subspan(1);
  absl::StatusOr<Flags> flags =
      ParseFlags(std::vector<std::string>(rest.begin(), rest.end()));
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
