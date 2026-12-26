// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// scripts/mkinitramfs.sh's TREE:debian-tool:PROGRAM pair (copy_deps of a
// program of a Debian tree): the program is installed at its Debian path when
// it is not in the root yet, its libraries come from the tree and not from
// the sysroot, and a library the tree lacks is an error that names the tree.
// The environment names the files: MKINITRAMFS, BUSYBOX, DCFS_READELF,
// DCFS_SYSROOT and DYNAMIC (a dynamically linked program).
#include <sys/types.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::dcfs::RunScript;
using ::dcfs::ScriptEnv;
using ::dcfs::ScriptNewDirectory;
using ::dcfs::ScriptOutcome;
using ::dcfs::ScriptPathFromEnv;
using ::dcfs::ScriptReadFile;
using ::dcfs::ScriptWriteFile;
using ::testing::HasSubstr;

// The tools mkinitramfs.sh runs, found on the host: it gets a PATH of these
// and nothing else, so what it needs of a host is what is listed.
constexpr std::string_view kTools[] = {
    "mktemp",  "rm",       "mkdir", "cp",  "ln", "chmod", "find",    "gzip",
    "dirname", "basename", "cat",   "sed", "dd", "grep",  "install", "sh"};
constexpr std::string_view kLibraryDirectory = "/lib/x86_64-linux-gnu/";
constexpr std::string_view kTreeLibraries = "/usr/lib/x86_64-linux-gnu/";

std::string HostTool(std::string_view name) {
  std::string path = ScriptEnv("PATH");
  size_t begin = 0;
  while (begin <= path.size()) {
    size_t end = path.find(':', begin);
    if (end == std::string::npos) end = path.size();
    std::string candidate = absl::StrCat(
        std::string_view(path).substr(begin, end - begin), "/", name);
    if (BackingFstatat(DirFd::kCwd, candidate).ok()) return candidate;
    begin = end + 1;
  }
  return "";
}

class MkinitramfsTreeTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(work_, ScriptNewDirectory("mkinitramfs"));
    ASSERT_THAT(MakeDirectory(work_ + "/tools"), IsOk());
    for (std::string_view tool : kTools) {
      std::string path = HostTool(tool);
      ASSERT_FALSE(path.empty()) << "the host has no " << tool;
      ASSERT_THAT(BackingSymlinkat(path, DirFd::kCwd,
                                   absl::StrCat(work_, "/tools/", tool)),
                  IsOk());
    }
    ASSERT_THAT(ScriptWriteFile(work_ + "/init", ""), IsOk());
    ASSERT_THAT(ScriptWriteFile(work_ + "/cost_lib.sh", ""), IsOk());
    ASSERT_THAT(ScriptWriteFile(work_ + "/testbin", "not an ELF file\n"),
                IsOk());
  }

  // A Debian tree of `program` (usr/bin/prog), with every versioned shared
  // library of the sysroot's glibc in it (each with `marker` appended, so
  // that a file of the archive can be told from the sysroot's) unless
  // `libraries` is false. Every library, not a fixed few: what a program
  // needs varies with the build (a sanitizer's runtime adds libresolv.so.2),
  // and a tree of a real Debian package carries all of its closure.
  static std::string MakeTree(const std::string &program_contents,
                              bool libraries, std::string_view marker) {
    absl::StatusOr<std::string> made = ScriptNewDirectory("mkinitramfs_tree");
    EXPECT_THAT(made, IsOk());
    if (!made.ok()) return "";
    std::string tree = *made;
    EXPECT_THAT(ScriptWriteFile(tree + "/usr/bin/prog", program_contents),
                IsOk());
    if (!libraries) return tree;
    absl::StatusOr<std::vector<std::string>> names = ListDirectory(
        absl::StrCat(ScriptPathFromEnv("DCFS_SYSROOT"), kLibraryDirectory));
    if (!names.ok()) {
      ADD_FAILURE() << names.status();
      return tree;
    }
    for (const std::string &library : *names) {
      // "libc.so" is a linker script and "libc.a" an archive: neither is
      // loaded, so only the names with a version after ".so" are libraries.
      if (!absl::StrContains(library, ".so.")) continue;
      absl::StatusOr<std::string> bytes = ScriptReadFile(absl::StrCat(
          ScriptPathFromEnv("DCFS_SYSROOT"), kLibraryDirectory, library));
      EXPECT_THAT(bytes, IsOk());
      if (!bytes.ok()) continue;
      EXPECT_THAT(ScriptWriteFile(absl::StrCat(tree, kTreeLibraries, library),
                                  absl::StrCat(*bytes, marker)),
                  IsOk());
    }
    return tree;
  }

  // Runs the unit mode with the pair `tree`:debian-tool:usr/bin/prog and the
  // archive in `out.cpio.gz` under the work directory.
  absl::StatusOr<ScriptOutcome> Run(const std::string &tree) {
    std::vector<std::pair<std::string, std::string>> environment = {
        {"PATH", work_ + "/tools"},
        {"DCFS_READELF", ScriptPathFromEnv("DCFS_READELF")},
        {"DCFS_SYSROOT", ScriptPathFromEnv("DCFS_SYSROOT")}};
    RemoveAll(work_ + "/out.cpio.gz");
    return RunScript(work_ + "/tools/sh",
                     {ScriptPathFromEnv("MKINITRAMFS"), "--unit", "out.cpio.gz",
                      ScriptPathFromEnv("BUSYBOX"), work_ + "/init",
                      work_ + "/cost_lib.sh", work_ + "/testbin", "-", "",
                      absl::StrCat(tree, ":debian-tool:usr/bin/prog")},
                     {.directory = work_,
                      .environment = environment,
                      .replace_environment = true});
  }

  // The archive unpacked under work/root; its path.
  std::string Unpack() {
    absl::StatusOr<std::string> root = ScriptNewDirectory("mkinitramfs_root");
    EXPECT_THAT(root, IsOk());
    if (!root.ok()) return "";
    std::vector<std::pair<std::string, std::string>> environment = {
        {"PATH", work_ + "/tools"}, {"BUSYBOX", ScriptPathFromEnv("BUSYBOX")}};
    absl::StatusOr<ScriptOutcome> unpacked =
        RunScript(work_ + "/tools/sh",
                  {"-c", absl::StrCat("gzip -dc ", work_,
                                      "/out.cpio.gz | \"$BUSYBOX\" cpio -id")},
                  {.directory = *root,
                   .environment = environment,
                   .replace_environment = true});
    EXPECT_THAT(unpacked, IsOk());
    if (unpacked.ok()) EXPECT_EQ(unpacked->exit_code, 0) << unpacked->output;
    return *root;
  }

  std::string work_;
};

// A program of the tree that is not in the root is installed at its path of
// the tree (install -D makes its directories).
TEST_F(MkinitramfsTreeTest, TheProgramIsInstalledAtItsDebianPath) {
  std::string tree = MakeTree("a program that is not an ELF file\n", false, "");
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, Run(tree));
  ASSERT_EQ(outcome.exit_code, 0) << outcome.output;
  std::string root = Unpack();
  ASSERT_OK_AND_ASSIGN(std::string installed,
                       ScriptReadFile(root + "/usr/bin/prog"));
  EXPECT_EQ(installed, "a program that is not an ELF file\n");
}

// The libraries of a tree's program come from that tree: the archive's libc
// is the tree's (marked), not the sysroot's.
TEST_F(MkinitramfsTreeTest, TheLibrariesComeFromTheTree) {
  ASSERT_OK_AND_ASSIGN(std::string program,
                       ScriptReadFile(ScriptPathFromEnv("DYNAMIC")));
  std::string tree = MakeTree(program, true, "tree");
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, Run(tree));
  ASSERT_EQ(outcome.exit_code, 0) << outcome.output;
  std::string root = Unpack();
  ASSERT_OK_AND_ASSIGN(
      std::string libc,
      ScriptReadFile(absl::StrCat(root, kTreeLibraries, "libc.so.6")));
  ASSERT_OK_AND_ASSIGN(
      std::string sysroot_libc,
      ScriptReadFile(absl::StrCat(ScriptPathFromEnv("DCFS_SYSROOT"),
                                  "/lib/x86_64-linux-gnu/libc.so.6")));
  EXPECT_EQ(libc, absl::StrCat(sysroot_libc, "tree"));
}

// A library the tree lacks is an error that names the library and the tree,
// not a silent gap and not a library of the sysroot.
TEST_F(MkinitramfsTreeTest, ALibraryTheTreeLacksIsAnErrorNamingTheTree) {
  ASSERT_OK_AND_ASSIGN(std::string program,
                       ScriptReadFile(ScriptPathFromEnv("DYNAMIC")));
  std::string tree = MakeTree(program, false, "");
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, Run(tree));
  EXPECT_NE(outcome.exit_code, 0);
  EXPECT_THAT(outcome.output, HasSubstr("needs lib"));
  EXPECT_THAT(outcome.output, HasSubstr(absl::StrCat("not in ", tree)));
  absl::StatusOr<off_t> size = FileSize(work_ + "/out.cpio.gz");
  EXPECT_TRUE(!size.ok() || *size == 0) << "an archive was left behind";
}

}  // namespace
}  // namespace dcfs
