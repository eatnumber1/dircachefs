// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_THIRD_PARTY_LINUX_NEED_FRAGMENT_H_
#define DCFS_THIRD_PARTY_LINUX_NEED_FRAGMENT_H_

// The kernel configuration a guest kernel needs, from the table of
// test/qemu/need_kernel_config.txt (its header defines the format): the
// `baseline` row, the rows of the needs the kernel provides, and the runner's
// own options (third_party/linux/qemu/runner.config). NeedFragment writes it as
// a Kconfig fragment; Check says which of its options a built .config lacks.

#include <string>
#include <string_view>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"

namespace dcfs {

// One option a kernel must have: `CONFIG_<name>=<value>`, value `y` (built
// in) or `m` (built in or a module).
struct NeedFragmentSetting {
  std::string name;  // with the CONFIG_ prefix
  char value = 'y';
  bool operator==(const NeedFragmentSetting &) const = default;
};

// The rows of need_kernel_config.txt: need name to its settings. A need that
// "is not a kernel option" has no settings.
using NeedFragmentTable =
    absl::btree_map<std::string, std::vector<NeedFragmentSetting>>;

// The table in `text`, held to every rule of the file's header that is a
// property of the file alone (tools/test_needs_test adds the rules that need
// the vocabulary of needs). An error, naming the need, for a row that does not
// have three non-empty fields; a token that is not CONFIG_[A-Z0-9_]+=y or =m,
// or options not separated by single spaces; `not a kernel option` without
// `: <reason>`; rows or options out of order; a need named twice or an option
// listed twice; an option of the baseline repeated in another row; or no
// baseline row.
absl::StatusOr<NeedFragmentTable> ParseNeedFragmentTable(std::string_view text);

// The needs of a file of `need | why` rows (test/qemu/uml_provides.txt), in
// its order; comments and empty lines are skipped.
absl::StatusOr<std::vector<std::string>> ParseNeedList(std::string_view text);

// The options of a runner fragment: one CONFIG_X=y per line, comments and
// empty lines skipped.
absl::StatusOr<std::vector<NeedFragmentSetting>> ParseNeedRunner(
    std::string_view text);

// What a kernel that provides `provides` needs, sorted by name and each once:
// the `baseline` row, those needs' rows and `runner`. An error for a need the
// table lacks, `baseline` among `provides`, or an option two sources give
// different values. `gone` names options the kernel's Kconfig no longer has
// (a series that made a feature always on): they are left out, and one that no
// source lists is an error, so that the list cannot outlive its row.
absl::StatusOr<std::vector<NeedFragmentSetting>> NeedFragmentExpected(
    const NeedFragmentTable &table, const std::vector<std::string> &provides,
    const std::vector<NeedFragmentSetting> &runner,
    const std::vector<std::string> &gone = {});

// The fragment's text: a comment line and one `CONFIG_X=v` line for each of
// `settings`.
std::string NeedFragment(const std::vector<NeedFragmentSetting> &settings);

// One line for each of `settings` that `config` (a built .config, or the
// fragments merged) does not have as its row says: `=y` must be `y`, `=m`
// must be `y` or `m`. Missing and `# CONFIG_X is not set` are findings.
std::vector<std::string> CheckNeedFragment(
    const std::vector<NeedFragmentSetting> &settings, std::string_view config);

}  // namespace dcfs

#endif  // DCFS_THIRD_PARTY_LINUX_NEED_FRAGMENT_H_
