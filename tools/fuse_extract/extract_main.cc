// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The rows of one kernel (analysis.h):
//   fuse_extract --kernel=LABEL --root=SRC --excluded=FILE --compile-log=FILE
//       --synchronous=FUNCTION --read=FILE --rules=FILE --stats=FILE
// `--read` is user_memory_read.txt, `--rules` reply_rules_read.txt
// (read_functions.h).
// `--excluded` lists the fs/fuse sources the config does not build (inputs.h),
// `--compile-log` is `make V=1`'s output for the rest, `--synchronous` the
// funnel member that waits for the reply (analysis.h). Run in the kernel's
// build directory. Rows to standard output, facts to `--stats`.
#include <algorithm>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/strip.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "clang/AST/ASTContext.h"
#include "clang/Frontend/ASTUnit.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/CommandLine.h"
#include "llvm/Support/ErrorOr.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/Signals.h"
#include "llvm/Support/raw_ostream.h"
#include "tools/fuse_extract/analysis.h"
#include "tools/fuse_extract/copies.h"
#include "tools/fuse_extract/inputs.h"
#include "tools/fuse_extract/opcodes.h"
#include "tools/fuse_extract/read_functions.h"
#include "tools/fuse_extract/replies.h"
#include "tools/fuse_extract/survey.h"
#include "tools/fuse_extract/table.h"

namespace {

constexpr char kUsage[] =
    "usage: fuse_extract --kernel=LABEL --root=DIR --excluded=FILE "
    "--read=FILE --rules=FILE --compile-log=FILE --synchronous=FUNCTION "
    "--stats=FILE\n";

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
  std::string read;   // user_memory_read.txt (read_functions.h)
  std::string rules;  // reply_rules_read.txt, the same
  std::string compile_log;
  // The funnel member of this kernel that waits for the reply (analysis.h,
  // SliceOptions::synchronous): there is no default.
  std::string synchronous;
  std::string stats;  // the file for the facts about the run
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
        !value("--read=", flags.read) && !value("--rules=", flags.rules) &&
        !value("--compile-log=", flags.compile_log) &&
        !value("--synchronous=", flags.synchronous) &&
        !value("--stats=", flags.stats)) {
      return absl::InvalidArgumentError(absl::StrCat("unknown ", argument));
    }
  }
  if (flags.kernel.empty() || flags.root.empty() || flags.excluded.empty() ||
      flags.read.empty() || flags.rules.empty() || flags.compile_log.empty() ||
      flags.synchronous.empty() || flags.stats.empty()) {
    return absl::InvalidArgumentError("every flag is required");
  }
  return flags;
}

// Files are read and listed by LLVM and not by dcfs/testonly:files, which links
// dcfs's system calls: the analysis of the kernels, minutes long, would run
// again at each change of those.
absl::StatusOr<std::string> ReadFile(const std::string &path) {
  llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> buffer =
      llvm::MemoryBuffer::getFile(path);
  if (std::error_code error = buffer.getError()) {
    return dcfs::ErrnoToStatus(error.value(), path);
  }
  return (*buffer)->getBuffer().str();
}

absl::Status WriteFile(const std::string &path, std::string_view text) {
  std::error_code error;
  llvm::raw_fd_ostream file(path, error);
  if (error) return dcfs::ErrnoToStatus(error.value(), path);
  file << text;
  file.close();
  if (file.has_error()) {
    return dcfs::ErrnoToStatus(file.error().value(), path);
  }
  return absl::OkStatus();
}

// The `.c` files directly in `directory`, as `prefix/NAME`, sorted.
absl::StatusOr<std::vector<std::string>> ListSources(
    const std::string &directory, std::string_view prefix) {
  std::vector<std::string> files;
  std::error_code error;
  for (llvm::sys::fs::directory_iterator entry(directory, error), end;
       !error && entry != end; entry.increment(error)) {
    std::string name = llvm::sys::path::filename(entry->path()).str();
    if (absl::EndsWith(name, ".c")) {
      files.push_back(absl::StrCat(prefix, "/", name));
    }
  }
  if (error) return dcfs::ErrnoToStatus(error.value(), directory);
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

struct Units {
  std::vector<std::unique_ptr<clang::ASTUnit>> units = {};
  std::vector<clang::ASTContext *> contexts = {};
};

// The units of `files`, compiled as `log` says, with `__user` in their types.
absl::StatusOr<Units> ParseUnits(const Flags &flags,
                                 const std::vector<std::string> &files,
                                 std::string_view log) {
  Units parsed;
  for (const std::string &file : files) {
    ASSIGN_OR_RETURN(std::vector<std::string> compile,
                     dcfs::CompileArguments(log, file));
    std::vector<std::string> arguments = {"-x", "c"};
    arguments.insert(arguments.end(), compile.begin(), compile.end());
    arguments.insert(arguments.end(), dcfs::kUserTags.begin(),
                     dcfs::kUserTags.end());
    std::string path = absl::StrCat(flags.root, "/", file);
    ASSIGN_OR_RETURN(std::string code, ReadFile(path));
    ASSIGN_OR_RETURN(std::unique_ptr<clang::ASTUnit> unit,
                     dcfs::ParseUnit(code, arguments, path));
    parsed.contexts.push_back(&unit->getASTContext());
    parsed.units.push_back(std::move(unit));
  }
  return parsed;
}

absl::StatusOr<std::vector<std::string>> Run(const Flags &flags) {
  ASSIGN_OR_RETURN(std::string log, ReadFile(flags.compile_log));
  ASSIGN_OR_RETURN(std::string excluded, ReadFile(flags.excluded));
  ASSIGN_OR_RETURN(
      std::vector<std::string> present,
      ListSources(absl::StrCat(flags.root, "/fs/fuse"), "fs/fuse"));
  ASSIGN_OR_RETURN(dcfs::UnitSplit split,
                   dcfs::SplitUnits(present, dcfs::ListLines(excluded), log));
  RETURN_IF_ERROR(WriteFile(
      flags.stats,
      absl::StrFormat("assertions: %s\nunits: %u analysed, %u excluded\n",
                      LlvmAssertionsAreOn() ? "on" : "off",
                      split.analysed.size(), split.excluded.size())));
  ASSIGN_OR_RETURN(std::string read_list, ReadFile(flags.read));
  ASSIGN_OR_RETURN(std::string rules_list, ReadFile(flags.rules));
  auto file = [&](const std::string &name) {
    return ReadFile(absl::StrCat(flags.root, "/", name));
  };
  ASSIGN_OR_RETURN(dcfs::ReadFunctions read,
                   dcfs::ReadIn(read_list, flags.kernel, file));
  ASSIGN_OR_RETURN(dcfs::ReadFunctions rules,
                   dcfs::ReadIn(rules_list, flags.kernel, file));
  ASSIGN_OR_RETURN(Units parsed, ParseUnits(flags, split.analysed, log));
  std::vector<clang::ASTContext *> &contexts = parsed.contexts;
  std::vector<std::string> by_hand =
      dcfs::HandBuiltRows(flags.kernel, contexts, flags.root);
  // The functions that build a request by hand, by the rows that say how.
  absl::btree_set<std::string> hand_built;
  for (const std::string &row : by_hand) {
    if (absl::StrContains(row, " | header=")) {
      std::string_view where = row;
      absl::ConsumePrefix(&where, absl::StrCat(flags.kernel, " "));
      hand_built.emplace(where.substr(0, where.find('#')));
    }
  }
  ASSIGN_OR_RETURN(
      std::vector<std::string> copies,
      dcfs::CopyRows(flags.kernel, contexts, flags.root, hand_built, read));
  ASSIGN_OR_RETURN(std::vector<std::string> rows,
                   dcfs::KernelRows(flags.kernel, contexts, flags.root,
                                    {.stages = {kCompatStage},
                                     .synchronous = {flags.synchronous}}));
  ASSIGN_OR_RETURN(std::vector<dcfs::Opcode> declared,
                   dcfs::DeclaredOpcodes(flags.kernel, contexts));
  ASSIGN_OR_RETURN(std::vector<std::string> replies,
                   dcfs::ReplyRows(flags.kernel, contexts, flags.root, rules,
                                   rows, declared));
  for (std::vector<std::string> more :
       {dcfs::ConsumerRows(flags.kernel, contexts, flags.root, Modelled()),
        dcfs::CompatRows(flags.kernel, contexts, flags.root, kCompatStage),
        std::move(by_hand), std::move(copies), std::move(replies)}) {
    rows.insert(rows.end(), more.begin(), more.end());
  }
  // The incomplete row and the opcode rows are both made from the rows so
  // far, so that they agree.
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
