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
  for (std::string_view list : {"absl_macros",
                                "bazel_clients",
                                "comment_blocks",
                                "errno",
                                "filesystem_choices",
                                "first_person",
                                "fixed_arrays",
                                "guest_shell",
                                "guest_shell_lines",
                                "kernel_citations",
                                "kernel_pins",
                                "libraries",
                                "line_citations",
                                "long_lines",
                                "markdown_form",
                                "non_ascii",
                                "one_copy",
                                "python_files",
                                "shell_absent_defaults",
                                "shell_files",
                                "shell_shebangs",
                                "sleeps",
                                "split_spans",
                                "step_numbers",
                                "test_tiers",
                                "unseeded",
                                "waiting_loops"}) {
    files[absl::StrCat("tools/repo_shape_", list, ".txt")] = kEmpty;
  }
  files["tools/carried_copies.txt"] =
      absl::StrCat(kEmpty, "third_party/ltp/stub.cc | ours | - | - | -\n");
  files["tools/licenses_allowed.txt"] =
      absl::StrCat(kEmpty, "PolyForm-Noncommercial-1.0.0 | ours\n");
  files["tools/repo_shape_models.txt"] = absl::StrCat(
      kEmpty, "all | tools | - | -\ngap: all | nothing here has a state\n");
  constexpr std::string_view kLicence =
      "# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0\n";
  files["third_party/ltp/BUILD.ltp"] = absl::StrCat(kLicence, R"(genrule(
    name = "configure_run",
    tools = ["@dircachefs//third_party/ltp:pkg_config"],
    cmd = "cp $(location @dircachefs//third_party/ltp:pkg_config) bin",
)
)");
  files["third_party/ltp/BUILD.bazel"] = absl::StrCat(kLicence, R"(cc_binary(
    name = "pkg_config",
    testonly = True,
    srcs = ["stub.cc"],
)
style_findings_here()
)");
  files["tools/BUILD.bazel"] = absl::StrCat(kLicence, R"py(cc_test(
    name = "style_checks_test",
    size = "small",
    timeout = "short",
    args = [
        "$(rootpaths :style_findings)",
        "$(rootpaths //third_party/ltp:style_findings)",
    ],
    data = [
        ":style_findings",
        "//third_party/ltp:style_findings",
    ],
)
style_findings_here()
)py");
  files["MODULE.bazel"] = kLicence;
  files["MODULE.bazel.lock"] = R"({"registryFileHashes": {}})";
  files["tools/sbom/pins.json"] =
      R"({"shipped": {}, "toolchain_runtime": {}, "shipped_debs": {},
          "bazel_dep": {}, "repository": {}, "script": {}, "build_only": {}})";
  for (std::string_view empty :
       {"dcfs/shipped_deps.txt", "third_party/debian/debs.lock",
        "third_party/debian/trixie_guest.lock",
        "third_party/debian/trixie_host.lock",
        "third_party/debian/trixie_python.lock",
        "third_party/debian/trixie_xfstests.lock",
        "third_party/debian/trixie_xfstests_build.lock",
        "tools/sbom/debian_sources.tsv"}) {
    files[empty] = "";
  }
  files["third_party/ltp/stub.cc"] = absl::StrCat("//", kLicence.substr(1));
  files["third_party/debian/README.md"] = "";
  files["third_party/ltp/README.md"] =
      "fcntl15 (the parent closes only `fd[0]`, and both regions are "
      "re-lockable before `fd[1]` closes, but\nregion two stays locked in a "
      "fork);\n";
  return files;
}

}  // namespace dcfs
