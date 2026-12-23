// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Every sh_test is a host_sh_test (test/qemu/host_sh.bzl, row F1523) or a
// known-unconverted one (a list that only shrinks), run-qemu.sh's too (row
// F1544); each sh_binary is an excluded one, with its reason.
// Inputs are the environment variables of this test's BUILD rule.
#include <algorithm>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using Prefixes = absl::btree_map<std::string_view, std::string_view>;

using testing::ElementsAre;
using testing::HasSubstr;
using testing::IsEmpty;
using testing::UnorderedElementsAreArray;

// The sh_tests that are not host_sh_tests yet, by label prefix. The list only
// shrinks: an entry that matches no sh_test fails, so converting the last
// test of one removes it.
const Prefixes &KnownUnconverted() {
  static const absl::NoDestructor<Prefixes> kPrefixes;
  return *kPrefixes;
}

// The BUILD files that hold sh_binary rules, and how many. Each is a program
// that drives something outside a hermetic test, so its commands are the
// machine's (F1523, "Open after the rewrite"):
//   tools/BUILD.bazel: smoke_readonly (mounts dcfs with FUSE and runs strace)
//     and reproducible_build (starts Bazel in two output bases, with git);
//   third_party/act/BUILD.bazel: act (starts docker).
const absl::btree_map<std::string_view, int> &ShBinaryFiles() {
  static const absl::NoDestructor<absl::btree_map<std::string_view, int>>
      kFiles({
          {"tools/BUILD.bazel", 2},
          {"third_party/act/BUILD.bazel", 1},
      });
  return *kFiles;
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
absl::btree_map<std::string, int> ShBinaryCounts(
    const std::vector<std::string> &paths) {
  absl::btree_map<std::string, int> counts;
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

// Whether `c` is a letter, a digit or one of `more`.
bool ContinuesAName(char c, std::string_view more) {
  if (absl::ascii_isalnum(static_cast<unsigned char>(c))) return true;
  return absl::StrContains(more, c);
}

// Whether `text` names `name` as a whole file name: not as the end of a longer
// one (cost_lib.sh is not lib.sh).
bool NamesFile(std::string_view text, std::string_view name) {
  for (size_t at = text.find(name); at != std::string_view::npos;
       at = text.find(name, at + 1)) {
    if (at > 0 && ContinuesAName(text[at - 1], "_-.")) continue;
    size_t end = at + name.size();
    if (end < text.size() && ContinuesAName(text[end], "_")) continue;
    return true;
  }
  return false;
}

// Whether `line`, which follows `before`, is text that runs nothing wherever
// it stands: after its spaces and tabs (the shell's blanks: a carriage
// return, form feed or vertical tab before the `#` makes a word of it) it
// starts with `#`, holds no quote, `$`, backquote or backslash,
// and `before` does not end in a backslash. In code it is a comment (it is
// not joined to the line before); inside a string or a here-document it is
// data that the line can neither close nor expand. This is no shell lexer:
// a comment that holds one of those characters is not told from code, and
// is a line like any other.
bool IsInert(std::string_view before, std::string_view line) {
  size_t start = line.find_first_not_of(" \t");
  if (start == std::string_view::npos) return false;
  line.remove_prefix(start);
  return absl::StartsWith(line, "#") && !absl::EndsWith(before, "\\") &&
         line.find_first_of("\"'$`\\") == std::string_view::npos;
}

// The lines of `text` that name `name`, each without the blanks around it,
// sorted: whatever the command (`.`, `source`, `sh`, `bash`, `"$SH"`, `env sh`,
// after `;` or `&&`, a path held in a variable), the file is read or run on
// the host if a host script says its name. Only an inert line is left out
// (IsInert); a line that reads nothing is an entry of KnownNotRead().
std::vector<std::string> NamingLines(std::string_view text,
                                     std::string_view name) {
  std::vector<std::string> lines;
  std::string_view before;
  for (std::string_view raw : absl::StrSplit(text, '\n')) {
    std::string_view line = absl::StripAsciiWhitespace(raw);
    if (NamesFile(line, name) && !IsInert(before, raw)) {
      lines.emplace_back(line);
    }
    before = raw;
  }
  absl::c_sort(lines);
  return lines;
}

struct HostText {
  std::string path;
  std::string text;
};

// A host script (its path) and a guest script (its file name) that it names
// without reading or running the file: exactly `lines`, sorted, as NamingLines
// gives them. A line added or changed is a new naming and is found, in this
// script as in any other, and the entry is then stale: whoever changes a line
// reads it again.
struct NotRead {
  std::string_view host;
  std::string_view guest;
  std::vector<std::string_view> lines;
};

// 8 entries:
// - run_qemu_verdict_test.sh passes boot.sh, casefold_tune_oops.sh and
//   mount_dcfs_systemd.sh to run-qemu.sh as the guest test to run (in the
//   guest), and names lib.sh in a message about its OOM pattern;
// - kernel_mode_test.sh writes noisy_kernel.sh and quiet_kernel.sh into canned
//   kernel command lines (dcfs_test=): they run in the guest;
// - mkinitramfs_test.sh writes a file of its own, $WORK/names.sh;
// - xfstests_notrun_test.sh has a canned log line `xfstests.sh: shard 1/6`.
const std::vector<NotRead> &KnownNotRead() {
  static const absl::NoDestructor<std::vector<NotRead>> kEntries(std::vector<
                                                                 NotRead>{
      {.host = "test/qemu/run_qemu_verdict_test.sh",
       .guest = "boot.sh",
       .lines =
           {
               R"sh("$WORK/kernel" "$WORK/initrd" boot.sh >"$WORK/stdout" 2>&1 || RC=$?)sh",
               R"sh(--cpus "$NOISY_CPUS" "$WORK/kernel" "$WORK/initrd" boot.sh >"$WORK/stdout" 2>&1 ||)sh",
           }},
      {.host = "test/qemu/run_qemu_verdict_test.sh",
       .guest = "casefold_tune_oops.sh",
       .lines =
           {
               R"sh("$WORK/kernel" "$WORK/initrd" casefold_tune_oops.sh >"$WORK/stdout" 2>&1 || RC=$?)sh",
               R"sh("$WORK/kernel" "$WORK/initrd" casefold_tune_oops.sh >"$WORK/stdout" 2>&1 || RC=$?)sh",
               R"sh(FLAG="--expect-kernel-failure casefold_tune_oops.sh")sh",
               R"sh(FLAG="--unit --expect-kernel-failure casefold_tune_oops.sh")sh",
           }},
      {.host = "test/qemu/run_qemu_verdict_test.sh",
       .guest = "mount_dcfs_systemd.sh",
       .lines =
           {
               R"sh("$WORK/kernel" "$WORK/initrd" mount_dcfs_systemd.sh vdb:ext4:8M >"$WORK/stdout" 2>&1 || RC=$?)sh",
               R"sh("$WORK/kernel" "$WORK/initrd" mount_dcfs_systemd.sh vdb:ext4:8M >"$WORK/stdout" 2>&1 || RC=$?)sh",
           }},
      {.host = "test/qemu/run_qemu_verdict_test.sh",
       .guest = "lib.sh",
       .lines =
           {
               R"sh([ -n "$OOM_INIT" ] && [ "$OOM_INIT" = "$OOM_LIB" ] || fail "lib.sh's OOM pattern differs from guest/init's")sh",
               R"sh(echo "PASS: guest/lib.sh's OOM pattern is guest/init's")sh",
           }},
      {.host = "test/qemu/kernel_mode_test.sh",
       .guest = "noisy_kernel.sh",
       .lines =
           {
               R"sh(tree "$WORK/noisy" 500 3000 0 100 2 "console=ttyS0 dcfs_accel=kvm dcfs_test=noisy_kernel.sh dcfs_noisy=1")sh",
           }},
      {.host = "test/qemu/kernel_mode_test.sh",
       .guest = "quiet_kernel.sh",
       .lines =
           {
               R"sh(tree "$WORK/quiet" 0 8640000 0 100 1 "console=ttyS0 dcfs_accel=kvm dcfs_test=quiet_kernel.sh")sh",
           }},
      {.host = "test/qemu/mkinitramfs_test.sh",
       .guest = "names.sh",
       .lines =
           {
               R"sh("$WORK/testbin" "$WORK/init" "$WORK/names.sh" && mv rel.cpio.gz "$2"))sh",
               R"sh(for n in init bin/busybox bin/dcfs bin/testutil tests/names.sh; do want "$WORK/e2e.cpio.gz" "$n"; done)sh",
               R"sh(printf '#!%s/sh\n' "$PATH" >"$WORK/names.sh")sh",
           }},
      {.host = "test/qemu/xfstests_notrun_test.sh",
       .guest = "xfstests.sh",
       .lines =
           {
               R"sh(xfstests.sh: shard 1/6)sh",
           }},
  });
  return *kEntries;
}

std::string_view BaseName(std::string_view path) {
  return path.substr(path.rfind('/') + 1);
}

bool IsKnownNotRead(const std::vector<NotRead> &known, std::string_view host,
                    std::string_view guest,
                    const std::vector<std::string> &lines) {
  return absl::c_any_of(known, [&](const NotRead &entry) {
    return entry.host == host && entry.guest == guest &&
           absl::c_equal(entry.lines, lines);
  });
}

// The guest scripts of the closure that a host script names, by file name on
// a code line, and that no host list holds: a guest script a host script
// reads or runs is read by host_script_commands_test as a host library (row
// F1569). `known` are the namings that read nothing.
std::vector<std::string> NamedGuestScriptsNotListed(
    const std::vector<std::string> &closure,
    const std::vector<std::string> &guest, const std::vector<std::string> &host,
    const std::vector<HostText> &texts, const std::vector<NotRead> &known) {
  std::vector<std::string> named;
  for (const std::string &path : closure) {
    if (!absl::c_linear_search(guest, path) ||
        absl::c_linear_search(host, path)) {
      continue;
    }
    std::string_view name = BaseName(path);
    if (absl::c_any_of(texts, [&](const HostText &host_text) {
          std::vector<std::string> lines = NamingLines(host_text.text, name);
          return !lines.empty() &&
                 !IsKnownNotRead(known, host_text.path, name, lines);
        })) {
      named.push_back(path);
    }
  }
  return named;
}

// The entries of `known` whose host script does not name the guest script on
// exactly those lines, each with the lines it does name it on.
std::vector<std::string> StaleNotRead(const std::vector<HostText> &texts,
                                      const std::vector<NotRead> &known) {
  std::vector<std::string> stale;
  for (const NotRead &entry : known) {
    std::vector<std::string> lines;
    for (const HostText &host_text : texts) {
      if (host_text.path == entry.host) {
        lines = NamingLines(host_text.text, entry.guest);
      }
    }
    if (!absl::c_equal(entry.lines, lines)) {
      stale.push_back(absl::StrCat(entry.host, " ", entry.guest, ":\n",
                                   absl::StrJoin(lines, "\n")));
    }
  }
  return stale;
}

// The guest scripts among `closure` (what host tests that do not run a guest
// ship) that no host list holds.
std::vector<std::string> GuestScriptsOfHostTests(
    const std::vector<std::string> &closure,
    const std::vector<std::string> &guest,
    const std::vector<std::string> &host) {
  std::vector<std::string> listed_not;
  for (const std::string &path : closure) {
    if (absl::c_linear_search(guest, path) &&
        !absl::c_linear_search(host, path)) {
      listed_not.push_back(path);
    }
  }
  return listed_not;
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
      << "an sh_test that is not a host_sh_test (test/qemu/host_sh.bzl); "
         "fix: make it a host_sh_test (test/qemu/host_sh.bzl)";
  EXPECT_THAT(StalePrefixes(untagged, KnownUnconverted()), IsEmpty())
      << "no sh_test is left of it: remove it from KnownUnconverted()";
}

TEST(HostShStructure, EveryHostShTestScriptIsReadAsOne) {
  std::vector<std::string> scripts =
      PathsOfLabels(Lines(ReadFile(RequiredVariable("HOST_SH_SCRIPTS"))));
  EXPECT_THAT(scripts, UnorderedElementsAreArray(Words("HOST_SH_ENTRIES")))
      << "//test/qemu:host_entry_scripts is not the host_sh_test scripts; "
         "fix: make its srcs exactly the scripts of the host_sh_test rules "
         "(test/qemu/BUILD.bazel)";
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
    EXPECT_TRUE(absl::StrContains(text, "HOST_SH_LAUNCHER"))
        << path
        << ": does not name HOST_SH_LAUNCHER; fix: run run-qemu.sh "
           "through the host_sh_launcher (test/qemu/host_sh.bzl)";
    EXPECT_FALSE(absl::StrContains(text, "/bin/sh"))
        << path
        << ": names /bin/sh; fix: remove it, since the launcher runs "
           "the script with its own sh (test/qemu/host_sh.bzl)";
  }
  std::string trace = ReadFile(RequiredVariable("TRACE_BZL"));
  // The trace tests pass the launcher and run-qemu.sh to the validator, and
  // //tools:trace_validate_test (GuestArgv) pins that it runs the launcher
  // with run-qemu.sh as its first argument.
  EXPECT_TRUE(
      absl::StrContains(trace, R"("launcher=" + sp(ctx.executable._launcher))"))
      << "formal/trace.bzl does not pass the launcher; fix: pass "
         "\"launcher=\" + sp(ctx.executable._launcher) to the validator";
  EXPECT_TRUE(
      absl::StrContains(trace, R"("run_qemu=" + sp(ctx.file._run_qemu))"))
      << "formal/trace.bzl does not pass run-qemu.sh; fix: pass "
         "\"run_qemu=\" + sp(ctx.file._run_qemu) to the validator";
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
    EXPECT_TRUE(absl::StrContains(rule, attribute))
        << attribute
        << " is not on the rule in test/qemu/host_sh.bzl; "
           "fix: put it back on the rule, as sh_test has it";
  }
}

TEST(HostShStructure, TheShBinariesAreTheExcludedOnes) {
  absl::btree_map<std::string, int> counts =
      ShBinaryCounts(Words("BUILD_FILES"));
  absl::btree_map<std::string, int> want;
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
  std::vector<std::string> sourced = Words("HOST_SH_SOURCED_GUEST");
  libraries.insert(libraries.end(), sourced.begin(), sourced.end());
  host.insert(host.end(), libraries.begin(), libraries.end());
  EXPECT_THAT(UnlistedScripts(closure, host, Words("GUEST_SCRIPTS")), IsEmpty())
      << "a shell file a host_sh_test ships, on no list: add it to "
         "//test/qemu:host_library_scripts (or host_entry_scripts)";
  EXPECT_THAT(StaleLibraries(closure, libraries), IsEmpty())
      << "in //test/qemu:host_library_scripts, in no host_sh_test's "
         "closure; fix: remove it from host_library_scripts in "
         "test/qemu/BUILD.bazel";
}

// A guest script that a host script names on a code line (any command; a
// comment does not count) is a host library wherever it lives: it is on a
// host list, read by host_script_commands_test, or its naming is one of
// KnownNotRead(). Not seen: a name built at run time, and a path a script gets
// only from the BUILD file (the test below covers the tests that run no
// guest).
TEST(HostShStructure, NoGuestScriptAHostScriptNamesIsOffTheHostLists) {
  std::vector<std::string> closure =
      PathsOfLabels(Lines(ReadFile(RequiredVariable("HOST_SH_CLOSURE"))));
  std::vector<std::string> host = Words("HOST_SH_ENTRIES");
  for (std::string_view variable :
       {"HOST_SH_LIBRARIES", "HOST_SH_SOURCED_GUEST"}) {
    std::vector<std::string> more = Words(variable);
    host.insert(host.end(), more.begin(), more.end());
  }
  std::vector<HostText> texts;
  texts.reserve(host.size());
  for (const std::string &path : host) {
    texts.push_back({.path = path, .text = ReadFile(path)});
  }
  EXPECT_THAT(NamedGuestScriptsNotListed(closure, Words("GUEST_SCRIPTS"), host,
                                         texts, KnownNotRead()),
              IsEmpty())
      << "a guest script a host script names, on no host list: add it to "
         "//test/qemu:host_sourced_guest_scripts (or KnownNotRead(), if the "
         "name is only text or an argument of a guest)";
  EXPECT_THAT(StaleNotRead(texts, KnownNotRead()), IsEmpty())
      << "in KnownNotRead(): the host script names the guest script on the "
         "lines printed, not on the entry's; fix: set the entry's lines to "
         "the lines printed (KnownNotRead() in this file)";
}

// The guest scripts that the host tests which do not run a guest ship (as
// data or in args or env: the path a script is given is not in its text) are
// read on the host. //tools:host_only_closure leaves out guest_syntax_test.sh,
// which holds every guest script only to check its syntax.
TEST(HostShStructure, NoGuestScriptAHostOnlyTestShipsIsOffTheHostLists) {
  std::vector<std::string> closure = PathsOfLabels(
      Lines(ReadFile(RequiredVariable("HOST_SH_HOST_ONLY_CLOSURE"))));
  std::vector<std::string> host = Words("HOST_SH_ENTRIES");
  for (std::string_view variable :
       {"HOST_SH_LIBRARIES", "HOST_SH_SOURCED_GUEST"}) {
    std::vector<std::string> more = Words(variable);
    host.insert(host.end(), more.begin(), more.end());
  }
  // Read as data, not run or sourced: run_qemu_verdict_test.sh seds the OOM
  // pattern out of guest/lib.sh and compares it with guest/init's.
  host.emplace_back("test/qemu/guest/lib.sh");
  EXPECT_THAT(GuestScriptsOfHostTests(closure, Words("GUEST_SCRIPTS"), host),
              IsEmpty())
      << "a guest script a host test ships, on no host list: add it to "
         "//test/qemu:host_sourced_guest_scripts";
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

TEST(HostShStructure, FindsAGuestScriptAHostTestShipsAndNoListHolds) {
  std::vector<std::string> guest = {"t/guest/a_lib.sh", "t/guest/b.sh"};
  EXPECT_THAT(GuestScriptsOfHostTests({"t/guest/a_lib.sh", "t/x.sh"}, guest,
                                      {"t/x.sh"}),
              ElementsAre("t/guest/a_lib.sh"));
  EXPECT_THAT(GuestScriptsOfHostTests({"t/guest/a_lib.sh"}, guest,
                                      {"t/guest/a_lib.sh"}),
              IsEmpty());
}

TEST(HostShStructure, FindsAGuestScriptAHostScriptNamesAndNoListHolds) {
  std::vector<std::string> closure = {"t/guest/foo_lib.sh", "t/guest/g.sh",
                                      "t/guest/lib.sh"};
  const std::vector<std::string> &guest = closure;
  std::vector<std::string> host = {"a/e.sh"};
  auto named = [&](const std::string &text) {
    return NamedGuestScriptsNotListed(closure, guest, host,
                                      {{.path = "d/h.sh", .text = text}}, {});
  };
  // Named by path, not listed; named and listed.
  EXPECT_THAT(named(". \"$DIR/guest/foo_lib.sh\"\n"),
              ElementsAre("t/guest/foo_lib.sh"));
  host.emplace_back("t/guest/foo_lib.sh");
  EXPECT_THAT(named(". \"$DIR/guest/foo_lib.sh\"\n"), IsEmpty());
  host.pop_back();
  // Any command, any place on a line: the name is what counts.
  for (std::string_view line :
       {"bash \"$d/g.sh\"", "x=1; . g.sh", "\"$SH\" g.sh", ".\tg.sh",
        "env sh g.sh", "cd d && . g.sh", "script=$(dirname \"$0\")/g.sh",
        "echo \"# g.sh\"", "sh g.sh # and a comment", "x=1 # sh g.sh",
        "n=${#a}; . g.sh", R"(echo "a\" #b"; . g.sh)",
        "echo $'it\\'s # x'; . ./g.sh",
        // A line that starts with `#` and is not a comment: joined to the
        // line before, or the end of a string.
        "echo foo\\\n#; . ./g.sh", "x=\"a\n# c\"; . ./g.sh",
        "x='a\n  # c'; . ./g.sh", "cat <<E\n# $(. ./g.sh)\nE",
        "cat <<E\n# `. ./g.sh`\nE",
        // A backslash alone: an escape that ends the comment once the string
        // is run.
        "x=$'a\n#\\x0a. ./g.sh\n'; eval \"$x\"",
        // Not the shell's blanks: the `#` is inside a word.
        "\r# ; . ./g.sh", "\f# ; . ./g.sh", " \v# ; . ./g.sh"}) {
    EXPECT_THAT(named(std::string(line)), ElementsAre("t/guest/g.sh")) << line;
  }
  // A whole-line comment that can close and expand nothing, or the end of
  // another name, is not named.
  for (std::string_view line :
       {"# . g.sh", "  # sh g.sh; see g.sh", "x=1\n\t# g.sh (a note)",
        "source cost_lib.sh"}) {
    EXPECT_THAT(named(std::string(line)), IsEmpty()) << line;
  }
  // Not a guest script: another list's business.
  EXPECT_THAT(
      NamedGuestScriptsNotListed(closure, {}, {},
                                 {{.path = "d/h.sh", .text = ". g.sh\n"}}, {}),
      IsEmpty());
  // A known naming that reads nothing is let through, only for its host
  // script; a known one that the script does not make is stale.
  std::vector<NotRead> known = {
      {.host = "d/h.sh", .guest = "g.sh", .lines = {"x g.sh"}}};
  auto known_named = [&](const std::string &script, const std::string &text) {
    return NamedGuestScriptsNotListed(closure, guest, host,
                                      {{.path = script, .text = text}}, known);
  };
  EXPECT_THAT(known_named("d/h.sh", "  x g.sh\n"), IsEmpty());
  // Another script of the same file name is another script.
  EXPECT_THAT(known_named("e/h.sh", "x g.sh"), ElementsAre("t/guest/g.sh"));
  EXPECT_THAT(StaleNotRead({{.path = "d/h.sh", .text = "x g.sh"},
                            {.path = "e/h.sh", .text = "y g.sh"}},
                           known),
              IsEmpty());
  EXPECT_THAT(StaleNotRead({{.path = "d/h.sh", .text = "nothing"}}, known),
              ElementsAre("d/h.sh g.sh:\n"));
  // The exception is for its lines: a line more that names the script, or
  // the known line changed (into a read, or by a comment), is a new naming,
  // and the entry is stale.
  for (std::string_view text :
       {"x g.sh\n. \"$DIR/guest/g.sh\"\n", ". g.sh", "x g.sh # why"}) {
    EXPECT_THAT(known_named("d/h.sh", std::string(text)),
                ElementsAre("t/guest/g.sh"))
        << text;
    EXPECT_THAT(
        StaleNotRead({{.path = "d/h.sh", .text = std::string(text)}}, known),
        ElementsAre(HasSubstr("d/h.sh g.sh:\n")))
        << text;
  }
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
