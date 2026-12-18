// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every sh_test is a host_sh_test (test/qemu/host_sh.bzl, row F1523) or a
// known-unconverted one (a list that only shrinks), run-qemu.sh's too (row
// F1544); each sh_binary is an excluded one, with its reason.
// Inputs: UNTAGGED_SH_TESTS (//tools:untagged_sh_tests); HOST_SH_SCRIPTS
// (//tools:host_sh_scripts); HOST_SH_ENTRIES and HOST_SH_LIBRARIES, what
// host_script_commands_test reads; HOST_SH_CLOSURE, every .sh in a
// host_sh_test's srcs or data closure (//tools:host_sh_closure); GUEST_SCRIPTS
// (//test/qemu:guest_scripts); BUILD_FILES, for the sh_binary rules.
#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using Prefixes = std::map<std::string_view, std::string_view>;

using testing::ElementsAre;
using testing::IsEmpty;
using testing::UnorderedElementsAreArray;

// The sh_tests that are not host_sh_tests yet, by label prefix. The list only
// shrinks: an entry that matches no sh_test fails, so converting the last
// test of one removes it.
const Prefixes &KnownUnconverted() {
  static const Prefixes kPrefixes = {};
  return kPrefixes;
}

// The BUILD files that hold sh_binary rules, and how many. Each is a program
// that drives something outside a hermetic test, so its commands are the
// machine's (F1523, "Open after the rewrite"):
//   tools/BUILD.bazel: smoke_readonly (mounts dcfs with FUSE and runs strace)
//     and reproducible_build (starts Bazel in two output bases, with git);
//   third_party/act/BUILD.bazel: act (starts docker).
const std::map<std::string_view, int> &ShBinaryFiles() {
  static const std::map<std::string_view, int> kFiles = {
      {"tools/BUILD.bazel", 2},
      {"third_party/act/BUILD.bazel", 1},
  };
  return kFiles;
}

std::string ReadFile(const std::string &path) {
  std::ifstream in(path);
  EXPECT_TRUE(in.is_open()) << "cannot read " << path;
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::vector<std::string> Words(std::string_view variable) {
  return absl::StrSplit(RequiredVariable(variable), ' ', absl::SkipEmpty());
}

std::vector<std::string> Lines(const std::string &text) {
  return absl::StrSplit(text, '\n', absl::SkipEmpty());
}

// The sh_test labels that match no known-unconverted prefix.
std::vector<std::string> Converted(const std::vector<std::string> &untagged,
                                   const Prefixes &known_prefixes) {
  std::vector<std::string> unknown;
  for (const std::string &label : untagged) {
    bool known = std::ranges::any_of(known_prefixes, [&](const auto &entry) {
      return absl::StartsWith(label, entry.first);
    });
    if (!known) unknown.push_back(label);
  }
  return unknown;
}

// The known-unconverted prefixes that no sh_test matches any more.
std::vector<std::string_view> StalePrefixes(
    const std::vector<std::string> &untagged, const Prefixes &known_prefixes) {
  std::vector<std::string_view> stale;
  for (const auto &entry : known_prefixes) {
    bool used = std::ranges::any_of(untagged, [&](const std::string &label) {
      return absl::StartsWith(label, entry.first);
    });
    if (!used) stale.push_back(entry.first);
  }
  return stale;
}

// //a/b:c/d.sh is the file a/b/c/d.sh.
std::string PathOfLabel(std::string_view label) {
  absl::ConsumePrefix(&label, "//");
  std::string path(label);
  if (absl::StartsWith(path, ":")) return path.substr(1);
  return absl::StrReplaceAll(path, {{":", "/"}});
}

std::vector<std::string> PathsOfLabels(const std::vector<std::string> &labels) {
  std::vector<std::string> paths;
  paths.reserve(labels.size());
  for (const std::string &label : labels) paths.push_back(PathOfLabel(label));
  return paths;
}

// The sh_binary rules a BUILD file's text calls, not counting comments.
int ShBinaries(const std::string &text) {
  int count = 0;
  for (const std::string &line : Lines(text)) {
    if (absl::StartsWith(absl::StripLeadingAsciiWhitespace(line),
                         "sh_binary(")) {
      ++count;
    }
  }
  return count;
}

// Per BUILD file, the number of sh_binary rules it calls.
std::map<std::string, int> ShBinaryCounts(
    const std::vector<std::string> &paths) {
  std::map<std::string, int> counts;
  for (const std::string &path : paths) {
    if (int n = ShBinaries(ReadFile(path)); n > 0) counts[path] = n;
  }
  return counts;
}

// The .sh files of the closure that no host list and no guest list holds.
std::vector<std::string> UnlistedScripts(
    const std::vector<std::string> &closure,
    const std::vector<std::string> &host,
    const std::vector<std::string> &guest) {
  std::vector<std::string> unlisted;
  for (const std::string &path : closure) {
    if (!absl::c_linear_search(host, path) &&
        !absl::c_linear_search(guest, path)) {
      unlisted.push_back(path);
    }
  }
  return unlisted;
}

// The library entries that no host_sh_test's closure holds.
std::vector<std::string> StaleLibraries(
    const std::vector<std::string> &closure,
    const std::vector<std::string> &libraries) {
  std::vector<std::string> stale;
  for (const std::string &path : libraries) {
    if (!absl::c_linear_search(closure, path)) stale.push_back(path);
  }
  return stale;
}

TEST(HostShStructure, EveryShTestIsAHostShTestOrKnownUnconverted) {
  std::vector<std::string> untagged =
      Lines(ReadFile(RequiredVariable("UNTAGGED_SH_TESTS")));
  EXPECT_THAT(Converted(untagged, KnownUnconverted()), IsEmpty())
      << "an sh_test that is not a host_sh_test (test/qemu/host_sh.bzl)";
  EXPECT_THAT(StalePrefixes(untagged, KnownUnconverted()), IsEmpty())
      << "no sh_test is left of it: remove it from KnownUnconverted()";
}

TEST(HostShStructure, EveryHostShTestScriptIsReadAsOne) {
  std::vector<std::string> scripts =
      PathsOfLabels(Lines(ReadFile(RequiredVariable("HOST_SH_SCRIPTS"))));
  EXPECT_THAT(scripts, UnorderedElementsAreArray(Words("HOST_SH_ENTRIES")))
      << "//test/qemu:host_entry_scripts is not the host_sh_test scripts";
}

// run-qemu.sh's tests are host_sh_tests (the sh_test check above); what else
// starts it is the C++ fake of its tests (test/qemu/run_qemu_fake.h) and the
// trace tests (formal/trace.bzl): by host_sh_launcher, and not by `sh` or its
// shebang, which are the machine's (row F1544).
TEST(HostShStructure, RunQemuIsStartedByTheLauncherAlone) {
  std::vector<std::string> drivers = Words("RUN_QEMU_DRIVERS");
  ASSERT_FALSE(drivers.empty());
  for (const std::string &path : drivers) {
    if (absl::EndsWith(path, ".bzl")) continue;  // the rule: checked below
    std::string text = ReadFile(path);
    EXPECT_TRUE(absl::StrContains(text, "HOST_SH_LAUNCHER")) << path;
    EXPECT_FALSE(absl::StrContains(text, "/bin/sh")) << path;
  }
  std::string trace = ReadFile(RequiredVariable("TRACE_BZL"));
  // The trace tests pass the launcher and run-qemu.sh to the validator, and
  // //tools:trace_validate_test (GuestArgv) pins that it runs the launcher
  // with run-qemu.sh as its first argument.
  EXPECT_TRUE(absl::StrContains(
      trace, R"("launcher=" + sp(ctx.executable._launcher))"));
  EXPECT_TRUE(
      absl::StrContains(trace, R"("run_qemu=" + sp(ctx.file._run_qemu))"));
}

// A guest test's coverage reaches `bazel coverage`'s combined report only if
// its rule names the merger and the collector, as sh_test does: without them
// run-qemu.sh's lcov files in COVERAGE_DIR are never gathered, and dcfs's
// coverage from every guest test silently drops (row F1544, measured).
TEST(HostShStructure, TheRuleKeepsTheCoverageAttributes) {
  std::string rule;
  for (const std::string &path : Words("RUN_QEMU_DRIVERS")) {
    if (absl::EndsWith(path, "host_sh.bzl")) rule = ReadFile(path);
  }
  ASSERT_FALSE(rule.empty()) << "host_sh.bzl is not among the drivers";
  for (std::string_view attribute :
       {"\"_lcov_merger\"", "\"_collect_cc_coverage\"",
        "name = \"output_generator\"", "tools/test:collect_cc_coverage"}) {
    EXPECT_TRUE(absl::StrContains(rule, attribute)) << attribute;
  }
}

TEST(HostShStructure, TheShBinariesAreTheExcludedOnes) {
  std::map<std::string, int> counts = ShBinaryCounts(Words("BUILD_FILES"));
  std::map<std::string, int> want;
  for (const auto &entry : ShBinaryFiles()) {
    want[std::string(entry.first)] = entry.second;
  }
  EXPECT_EQ(counts, want) << "an sh_binary has its own PATH, so it is a "
                             "reasoned exclusion in ShBinaryFiles()";
}

// A shell file that a host test ships is read by host_script_commands_test
// (a host list) or runs only in a guest (the guest scripts: guest/ of
// test/qemu, guest/init, the kernel-bug reproducers): one that is neither is
// a library nobody reads (row F1569).
TEST(HostShStructure, EveryShippedShellFileIsHostListedOrGuestOnly) {
  std::vector<std::string> closure =
      PathsOfLabels(Lines(ReadFile(RequiredVariable("HOST_SH_CLOSURE"))));
  std::vector<std::string> host = Words("HOST_SH_ENTRIES");
  std::vector<std::string> libraries = Words("HOST_SH_LIBRARIES");
  host.insert(host.end(), libraries.begin(), libraries.end());
  EXPECT_THAT(UnlistedScripts(closure, host, Words("GUEST_SCRIPTS")), IsEmpty())
      << "a shell file a host_sh_test ships, on no list: add it to "
         "//test/qemu:host_library_scripts (or host_entry_scripts)";
  EXPECT_THAT(StaleLibraries(closure, libraries), IsEmpty())
      << "in //test/qemu:host_library_scripts, in no host_sh_test's closure";
}

// The checks find what they are for.
TEST(HostShStructure, FindsAnUnlistedScriptAndAStaleLibrary) {
  std::vector<std::string> closure = {"a/e.sh", "a/lib.sh", "t/guest/g.sh",
                                      "t/guest/init", "k/reproduce.sh"};
  std::vector<std::string> host = {"a/e.sh", "a/lib.sh"};
  std::vector<std::string> guest = {"t/guest/g.sh", "t/guest/init",
                                    "k/reproduce.sh"};
  EXPECT_THAT(UnlistedScripts(closure, host, guest), IsEmpty());
  EXPECT_THAT(UnlistedScripts(closure, {"a/e.sh"}, guest),
              ElementsAre("a/lib.sh"));
  EXPECT_THAT(UnlistedScripts(closure, host, {"t/guest/g.sh"}),
              ElementsAre("t/guest/init", "k/reproduce.sh"));
  EXPECT_THAT(StaleLibraries(closure, {"a/lib.sh"}), IsEmpty());
  EXPECT_THAT(StaleLibraries(closure, {"a/lib.sh", "a/gone.sh"}),
              ElementsAre("a/gone.sh"));
}

// The checks find what they are for.
TEST(HostShStructure, FindsAnUnconvertedTestAndAStaleEntry) {
  Prefixes known = {{"//test/qemu:", "a"}, {"//x:y", "b"}};
  EXPECT_THAT(
      Converted({"//test/qemu:a_test", "//tools:b_test", "//x:y_test"}, known),
      ElementsAre("//tools:b_test"));
  EXPECT_THAT(StalePrefixes({"//test/qemu:a_test"}, known),
              ElementsAre("//x:y"));
  EXPECT_THAT(StalePrefixes({"//test/qemu:a_test", "//x:y_test"}, known),
              IsEmpty());
}

TEST(HostShStructure, ReadsLabelsAndShBinaryCalls) {
  EXPECT_EQ(PathOfLabel("//third_party/debian:scripts/a.sh"),
            "third_party/debian/scripts/a.sh");
  EXPECT_EQ(PathOfLabel("//:a.sh"), "a.sh");
  EXPECT_EQ(ShBinaries("sh_binary(\n    name = \"a\",\n)\n"
                       "# sh_binary(\n    sh_binary(\n"),
            2);
  EXPECT_EQ(ShBinaries("sh_test(\n    name = \"sh_binary(\",\n)\n"), 0);
}

}  // namespace
}  // namespace dcfs
