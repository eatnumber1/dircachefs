// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/clean_tree_testonly.h"

#include <string>
#include <string_view>

#include "absl/container/btree_map.h"
#include "absl/strings/str_cat.h"

namespace dcfs {

absl::btree_map<std::string, std::string> CleanTree() {
  constexpr std::string_view kEmpty = "# none\n# shrink-only: lines\n";
  absl::btree_map<std::string, std::string> files;
  for (std::string_view list :
       {"absl_macros",        "comment_blocks",    "errno",
        "filesystem_choices", "first_person",      "fixed_arrays",
        "guest_shell",        "guest_shell_lines", "kernel_citations",
        "kernel_pins",        "line_citations",    "long_lines",
        "markdown_form",      "non_ascii",         "shell_absent_defaults",
        "shell_files",        "shell_shebangs",    "sleeps",
        "split_spans",        "step_numbers",      "unseeded"}) {
    files[absl::StrCat("tools/repo_shape_", list, ".txt")] = kEmpty;
  }
  files["tools/carried_copies.txt"] = kEmpty;
  files["tools/licenses_allowed.txt"] =
      absl::StrCat(kEmpty, "PolyForm-Noncommercial-1.0.0 | ours\n");
  files["tools/repo_shape_models.txt"] = absl::StrCat(
      kEmpty, "all | tools | - | -\ngap: all | nothing here has a state\n");
  return files;
}

}  // namespace dcfs
