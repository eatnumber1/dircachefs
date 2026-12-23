// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Prints a golden file (test/qemu/guest/golden.h) as the running kernel
// expects it, for guest/strace_lib.sh's strace_golden:
//
//     golden_expand /tests/sync_point.golden
//
// or, with -b BUDGET_OP, the name of the budget rows (guest/*_budgets.txt) that
// the expansion calls for: BUDGET_OP, or BUDGET_OP-root-fsync if the expansion
// has the fsync of the source's root (golden.h, BudgetOpOfGolden).
//
// Exit status 0, or 1 with the reason on standard error.
#include <sys/utsname.h>

#include <string>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_format.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/files.h"
#include "test/qemu/guest/golden.h"

namespace {

// The arguments of `golden_expand -b BUDGET_OP GOLDEN_FILE`.
constexpr int kBudgetArguments = 4;
constexpr int kBudgetOpIndex = 2;
constexpr int kBudgetPathIndex = 3;

// Prints the golden at `path` for the running kernel, or, with `budget_op`,
// the name of the budget rows that its expansion calls for.
absl::Status Expand(const std::string &path, const std::string &budget_op) {
  ASSIGN_OR_RETURN(std::string golden, dcfs::ReadFileToString(path));
  ASSIGN_OR_RETURN(struct utsname kernel, dcfs::syscalls::uname());
  ASSIGN_OR_RETURN(std::string expanded,
                   dcfs::ExpandGolden(golden, kernel.release));
  if (budget_op.empty()) {
    absl::PrintF("%s", expanded);
  } else {
    absl::PrintF("%s\n", dcfs::BudgetOpOfGolden(expanded, budget_op));
  }
  return absl::OkStatus();
}

}  // namespace

// Only std::bad_alloc can escape (style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): see above.
int main(int argc, char **argv) {
  std::string path;
  std::string budget_op;
  if (argc == 2) {
    path = argv[1];
  } else if (argc == kBudgetArguments && std::string(argv[1]) == "-b") {
    budget_op = argv[kBudgetOpIndex];
    path = argv[kBudgetPathIndex];
  } else {
    absl::FPrintF(stderr, "usage: golden_expand [-b BUDGET_OP] GOLDEN_FILE\n");
    return 1;
  }
  absl::Status status = Expand(path, budget_op);
  if (!status.ok()) {
    absl::FPrintF(stderr, "golden_expand: %s: %s\n", path, status.ToString());
    return 1;
  }
  return 0;
}
