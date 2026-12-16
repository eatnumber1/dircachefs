// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The trixie package lists agree, and every dependency of a listed package is
// listed or left out on purpose. The sets of MODULE.bazel are explicit lists
// (`include_transitive = False`) so that a tree holds exactly them, and the
// same lists are in trixie_packages.bzl for the trees. A snapshot bump that
// gives a listed package a new dependency would leave it out silently until a
// program fails to find its library; MODULE.bazel.lock records each package's
// whole `depends_on`, and a dependency that is neither listed nor in
// NotNeeded() fails here instead. MODULE, LOCK and PACKAGES are the paths.
#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs::debian {
namespace {

using ::testing::IsEmpty;
using ::testing::Not;

using Lists = std::map<std::string, std::set<std::string>>;

// Left out on purpose: no program of ours needs them.
const std::set<std::string> &NotNeeded() {
  static const std::set<std::string> kNotNeeded = {
      // python3 (xfsprogs' xfs_scrub_all, fio's helper scripts) and what only
      // it and its libraries pull in.
      "python3", "python3-minimal", "python3.13", "python3.13-minimal",
      "python3-dbus", "libpython3-stdlib", "libpython3.13-minimal",
      "libpython3.13-stdlib", "libdbus-1-3", "libexpat1", "libffi8",
      "libdb5.3t64", "libbz2-1.0", "libsqlite3-0", "libreadline8t64",
      "readline-common", "libncursesw6", "libssl3t64",
      "openssl-provider-legacy", "libglib2.0-0t64", "libatomic1", "tzdata",
      "media-types", "netbase",
      // systemd (uuid-runtime's first alternative) and what only it needs.
      // libsystemd0 is in the lists of the programs that link it and not in
      // the guest's, which has none that does.
      "systemd", "libsystemd-shared", "libapparmor1", "libseccomp2",
      "libsystemd0",
      // Package management: nothing here installs a package.
      "dpkg", "debconf", "tar", "libacl1", "libmount1"};
  return kNotNeeded;
}

// The quoted names in `text` between the first `open` after `from` and the
// next `]`.
std::set<std::string> QuotedNames(std::string_view text, size_t from) {
  size_t begin = text.find('[', from);
  size_t end = text.find(']', begin);
  std::set<std::string> names;
  for (std::string_view line :
       absl::StrSplit(text.substr(begin, end - begin), '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (absl::ConsumePrefix(&line, R"(")") &&
        absl::ConsumeSuffix(&line, R"(",)")) {
      names.emplace(line);
    }
  }
  return names;
}

Lists ListsIn(std::string_view text, std::string_view before,
              std::string_view after) {
  Lists lists;
  for (std::string_view name :
       {"trixie_host", "trixie_guest", "trixie_python", "trixie_xfstests"}) {
    std::string marker = absl::StrCat(before, name, after);
    size_t at = text.find(marker);
    if (at == std::string_view::npos) continue;
    lists[std::string(name)] = QuotedNames(text, at);
  }
  return lists;
}

// {package: what it depends on}, from the deb_import repositories of the lock.
// The lock is pretty-printed JSON, and each spec reads `"target_name": ...`,
// `"urls": [` and the url, `"depends_on": [` and one `"/suite/pkg:amd64=ver"`
// per line, in that order (third_party/debian/scripts/lock_debs.sh reads it
// the same way).
std::map<std::string, std::set<std::string>> Dependencies(
    std::string_view lock) {
  std::map<std::string, std::set<std::string>> result;
  std::string package;
  bool in_urls = false;
  bool in_depends = false;
  bool trixie = false;
  for (std::string_view line : absl::StrSplit(lock, '\n')) {
    line = absl::StripAsciiWhitespace(line);
    if (absl::StartsWith(line, R"("target_name": ")")) {
      trixie = absl::StartsWith(line, R"("target_name": "trixie)");
      in_urls = in_depends = false;
    } else if (!trixie) {
      continue;
    } else if (line == R"("urls": [)") {
      in_urls = true;
    } else if (line == R"("depends_on": [)") {
      in_depends = true;
    } else if (in_urls) {
      size_t slash = line.rfind('/');
      std::string_view file = line.substr(slash + 1);
      package = std::string(file.substr(0, file.find('_')));
      result[package];
      in_urls = false;
    } else if (in_depends) {
      if (absl::StartsWith(line, "]")) {
        in_depends = false;
        continue;
      }
      line.remove_prefix(1);                      // the quote
      line.remove_prefix(line.find('/', 1) + 1);  // "/suite/"
      result[package].emplace(line.substr(0, line.find(':')));
    }
  }
  return result;
}

class TrixieListsTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        module_, script_test::ReadFile(script_test::PathFromEnv("MODULE")));
    ASSERT_OK_AND_ASSIGN(
        lock_, script_test::ReadFile(script_test::PathFromEnv("LOCK")));
    ASSERT_OK_AND_ASSIGN(
        bzl_, script_test::ReadFile(script_test::PathFromEnv("PACKAGES")));
  }

  std::string module_;
  std::string lock_;
  std::string bzl_;
};

TEST_F(TrixieListsTest, EachSetIsInMODULEWithoutTransitiveDependencies) {
  Lists in_module = ListsIn(module_, R"(dependency_set = ")", R"(",)");
  EXPECT_THAT(in_module, testing::SizeIs(4));
  size_t installs = 0;
  size_t at = 0;
  while ((at = module_.find(R"(dependency_set = "trixie_)", at)) !=
         std::string::npos) {
    size_t end = module_.find("\n)", at);
    EXPECT_THAT(module_.substr(at, end - at),
                testing::HasSubstr("include_transitive = False"));
    at = end;
    ++installs;
  }
  EXPECT_EQ(installs, 4u);
}

TEST_F(TrixieListsTest, TheListsOfMODULEAndOfTheBzlAreTheSame) {
  Lists in_module = ListsIn(module_, R"(dependency_set = ")", R"(",)");
  Lists in_bzl;
  for (const std::string &name :
       {"trixie_host", "trixie_guest", "trixie_python", "trixie_xfstests"}) {
    std::string constant = name;
    for (char &c : constant) c = absl::ascii_toupper(c);
    in_bzl[name] = QuotedNames(bzl_, bzl_.find(constant + " = ["));
  }
  EXPECT_EQ(in_module, in_bzl);
}

TEST_F(TrixieListsTest, EveryDependencyIsListedOrNotNeeded) {
  auto depends = Dependencies(lock_);
  ASSERT_THAT(depends, Not(IsEmpty()));
  for (const auto &[set, packages] :
       ListsIn(module_, R"(dependency_set = ")", R"(",)")) {
    for (const std::string &package : packages) {
      auto found = depends.find(package);
      ASSERT_NE(found, depends.end()) << package << " is not in the lock";
      std::vector<std::string> missing;
      for (const std::string &dependency : found->second) {
        if (!packages.contains(dependency) &&
            !NotNeeded().contains(dependency)) {
          missing.push_back(dependency);
        }
      }
      EXPECT_THAT(missing, IsEmpty())
          << package << " of " << set
          << " depends on packages that are in no list: add them to "
             "MODULE.bazel and trixie_packages.bzl, or to NotNeeded() with a "
             "reason: "
          << absl::StrJoin(missing, " ");
    }
  }
}

// The tools of alpine_kbuild (MODULE.bazel) are what the kernel build runs
// (third_party/linux/linux.bzl, qemu_kernel.bzl); S2b swaps them for the
// wrappers of the trixie host tree, so none may be missing.
TEST_F(TrixieListsTest, EveryAlpineKbuildToolHasAWrapper) {
  size_t at = module_.find(R"(name = "alpine_kbuild")");
  ASSERT_NE(at, std::string::npos);
  size_t tools = module_.find("tools = {", at);
  size_t end = module_.find("},", tools);
  ASSERT_NE(tools, std::string::npos);
  std::set<std::string> wrappers;
  for (std::string_view name :
       absl::StrSplit(script_test::Env("WRAPPERS"), ' ', absl::SkipEmpty())) {
    wrappers.emplace(name);
  }
  std::vector<std::string> missing;
  for (std::string_view line :
       absl::StrSplit(module_.substr(tools, end - tools), '\n')) {
    line = absl::StripAsciiWhitespace(line);
    size_t colon = line.find("\": \"");
    if (!absl::StartsWith(line, "\"") || colon == std::string_view::npos) {
      continue;
    }
    std::string name(line.substr(1, colon - 1));
    if (!wrappers.contains(name)) {
      missing.push_back(name);
    }
  }
  EXPECT_THAT(missing, IsEmpty()) << absl::StrJoin(missing, " ");
  // What the QEMU kernel's objtool and bzImage steps run besides.
  for (const char *name : {"awk", "dd", "diff", "install"}) {
    EXPECT_TRUE(wrappers.contains(name)) << name;
  }
}

// The tools the kernel builds run by bare name: the `_USED` list of linux.bzl
// (less clang, the pinned LLVM's), the three it adds (bc, bison, m4), and what
// qemu_kernel.bzl declares (dd, diff, install, pahole, python3) are all
// wrappers of the trixie host tree, now that `kbuild` is //third_party/debian.
TEST_F(TrixieListsTest, EveryToolOfTheKernelBuildHasAWrapper) {
  ASSERT_OK_AND_ASSIGN(
      std::string linux_bzl,
      script_test::ReadFile(script_test::PathFromEnv("LINUX_BZL")));
  size_t used = linux_bzl.find("\n_USED = [");
  ASSERT_NE(used, std::string::npos);
  std::set<std::string> wrappers;
  for (std::string_view name :
       absl::StrSplit(script_test::Env("WRAPPERS"), ' ', absl::SkipEmpty())) {
    wrappers.emplace(name);
  }
  std::set<std::string> needed = {"bc",      "bison", "dd",     "diff",
                                  "install", "m4",    "pahole", "python3"};
  for (std::string_view part : absl::StrSplit(
           linux_bzl.substr(used, linux_bzl.find(']', used) - used), '"')) {
    // Every second piece of a split at the quotes is a quoted name.
    if (!part.empty() && absl::ascii_isalnum(part[0])) needed.emplace(part);
  }
  needed.erase("clang");  // the pinned LLVM's
  std::vector<std::string> missing;
  for (const std::string &name : needed) {
    if (!wrappers.contains(name)) missing.push_back(name);
  }
  EXPECT_GT(needed.size(), 50u);
  EXPECT_THAT(missing, IsEmpty()) << absl::StrJoin(missing, " ");
}

TEST_F(TrixieListsTest, WhatIsLeftOutIsLeftOut) {
  for (const auto &[set, packages] :
       ListsIn(module_, R"(dependency_set = ")", R"(",)")) {
    EXPECT_FALSE(packages.contains("python3")) << set;
    EXPECT_FALSE(packages.contains("systemd")) << set;
  }
}

}  // namespace
}  // namespace dcfs::debian
