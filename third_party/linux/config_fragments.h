// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether a kernel's .config holds what its Kconfig fragments ask for. Kconfig
// silently drops an option with unmet dependencies, and merge_config.sh takes
// two fragments that disagree.
#ifndef DCFS_THIRD_PARTY_LINUX_CONFIG_FRAGMENTS_H_
#define DCFS_THIRD_PARTY_LINUX_CONFIG_FRAGMENTS_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dcfs {

struct ConfigFragment {
  std::string name;
  std::string text;
};

// One line for each way `config` is not what `fragments` say. A line of a
// fragment is `CONFIG_X=value` or `# CONFIG_X is not set`, and `config` must
// hold exactly that line; any other is a comment, empty or malformed. No option
// is in two lines of the fragments, as there is no order in which one would
// override the other. A fragment ends in a newline: merge_config.sh would glue
// its last line to the next one's first.
std::vector<std::string> FragmentProblems(
    std::string_view config, std::span<const ConfigFragment> fragments);

}  // namespace dcfs

#endif  // DCFS_THIRD_PARTY_LINUX_CONFIG_FRAGMENTS_H_
