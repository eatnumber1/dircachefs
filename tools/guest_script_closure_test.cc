// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A guest test boots the scripts it runs and no others (row F1479). Its
// qemu_test has an archive of those scripts and a list file of what the
// archive's closure holds, built beside it; a change to guest/cancel.sh must
// reach the tests that run or source it and no other. So: every script
// guest_test_graph reads as a test's own file (its script and what it
// sources) is in the test's list, which may hold more (the scripts it only
// names); and guest/cancel.sh is in the lists of the tests that run it and
// of none else. Reads //tools:test_graph, and the lists and the scripts as
// data.
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/guest_test_graph.h"
#include "tools/test_environment.h"

namespace {

namespace fs = std::filesystem;
using ::dcfs::GuestRule;
using ::dcfs::ReadGuestGraph;

constexpr std::string_view kGuest = "//test/qemu:guest/";
constexpr std::string_view kArchive = "//test/qemu:scripts_";
constexpr std::string_view kArchiveSuffix = ".cpio.gz";
// Fewer guest tests than this in the graph means it was not read.
constexpr size_t kFewGuestTests = 100;
// The failures a failing test lists.
constexpr size_t kListedFailures = 5;

std::string Slurp(const fs::path &path) {
  std::ifstream in(path);
  EXPECT_TRUE(in.is_open()) << path;
  std::stringstream text;
  text << in.rdbuf();
  return text.str();
}

// The archive a qemu_test boots its scripts from, or "".
std::string ArchiveOf(const GuestRule &rule) {
  for (const std::string &data : rule.data) {
    if (absl::StartsWith(data, kArchive) &&
        absl::EndsWith(data, kArchiveSuffix)) {
      return data;
    }
  }
  return "";
}

// The file names in the list beside an archive.
absl::btree_set<std::string> ListOf(const std::string &archive,
                                    const fs::path &root) {
  std::string path =
      archive.substr(2, archive.size() - 2 - kArchiveSuffix.size());
  path.replace(path.find(':'), 1, "/");
  absl::btree_set<std::string> names;
  for (std::string_view line :
       absl::StrSplit(Slurp(root / absl::StrCat(path, ".list")), '\n')) {
    if (!line.empty()) names.insert(std::string(line));
  }
  return names;
}

class GuestScriptClosure : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = fs::path(dcfs::RequiredVariable("TEST_SRCDIR")) /
            dcfs::RequiredVariable("TEST_WORKSPACE");
    rules_ = ReadGuestGraph(Slurp(dcfs::RequiredVariable("TEST_GRAPH")));
    for (const auto &[label, rule] : rules_) {
      // A qemu_test's QEMU target, or the UML target of one that has none
      // (its archive is in the --scripts it passes to the runner).
      bool qemu = rule.kind == "_host_sh_test" && dcfs::IsGuestTest(rule) &&
                  !absl::c_linear_search(rule.args, "--unit");
      bool uml = dcfs::IsUmlGuestTest(rule) &&
                 absl::c_linear_search(rule.args, "--scripts");
      if (qemu || uml) tests_.push_back(label);
    }
  }

  fs::path root_;
  absl::btree_map<std::string, GuestRule> rules_;
  std::vector<std::string> tests_;
};

TEST_F(GuestScriptClosure, EveryGuestTestsListHoldsItsOwnScripts) {
  ASSERT_GT(tests_.size(), kFewGuestTests) << "the graph holds few guest tests";
  std::vector<std::string> wrong;
  for (const std::string &label : tests_) {
    std::string archive = ArchiveOf(rules_.at(label));
    if (archive.empty()) {
      wrong.push_back(absl::StrCat(
          label,
          ": no scripts archive in its data; fix: build the test with "
          "qemu_test, which gives it its archive (test/qemu/qemu_test.bzl, "
          "scripts_cpio)"));
      continue;
    }
    absl::btree_set<std::string> list = ListOf(archive, root_);
    std::vector<std::string> missing;
    for (const std::string &own : dcfs::GuestOwnFiles(label, rules_, root_)) {
      if (!absl::StartsWith(own, kGuest) || !absl::EndsWith(own, ".sh")) {
        continue;
      }
      std::string name = own.substr(kGuest.size());
      if (!list.contains(name)) missing.push_back(name);
    }
    if (!missing.empty()) {
      wrong.push_back(absl::StrCat(
          label, ": its list lacks ", absl::StrJoin(missing, " "),
          "; fix: the list is the closure of the script the test runs "
          "(test/qemu/guest_closure.h): make that script name the file, or, "
          "if it does, the scanner (test/qemu/guest_closure.h) missed the "
          "spelling; or pass the right script to its qemu_test"));
    }
  }
  if (wrong.size() > kListedFailures) wrong.resize(kListedFailures);
  EXPECT_THAT(wrong, ::testing::IsEmpty())
      << "guest tests (the first five of those) whose archive would lack a"
      << " script of their own";
}

// One script of few users: guest/cancel.sh is in the lists of the tests that
// run it, whichever file system they boot, and of no other test.
TEST_F(GuestScriptClosure, EveryUmlGuestWithScriptsIsChecked) {
  for (std::string label :
       {"//test/qemu:cancel_test_uml", "//test/qemu:mount_dcfs_test_uml",
        "//test/qemu:idle_long_test_uml",
        "//test/qemu:pjdfstest_chown_test_ext4_uml"}) {
    EXPECT_THAT(tests_, ::testing::Contains(label))
        << label << " has a scripts archive and is no QEMU target: its "
        << "closure must be checked as a QEMU target's is";
  }
}

TEST_F(GuestScriptClosure, OnlyTheTestsThatRunCancelHoldIt) {
  absl::btree_set<std::string> holders;
  absl::btree_set<std::string> runners;
  for (const std::string &label : tests_) {
    std::string archive = ArchiveOf(rules_.at(label));
    if (!archive.empty() && ListOf(archive, root_).contains("cancel.sh")) {
      holders.insert(label);
    }
    if (absl::c_linear_search(rules_.at(label).args, "cancel.sh")) {
      runners.insert(label);
    }
  }
  EXPECT_THAT(runners, ::testing::Not(::testing::IsEmpty()));
  EXPECT_EQ(holders, runners)
      << "the tests whose archive lists guest/cancel.sh are not the tests "
         "that run it; fix: a test that holds it without running it has a "
         "script that names cancel.sh: stop it naming it, or run it "
         "(test/qemu/qemu_test.bzl)";
}

}  // namespace
