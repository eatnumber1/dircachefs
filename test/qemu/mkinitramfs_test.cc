// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// scripts/mkinitramfs.sh: what its two modes put in the archive, that a
// failing cpio or readelf fails it and leaves no archive, and where the
// libraries of a dynamically linked program come from: the toolchain's
// sysroot, or for a program of a Debian tree (TREE:debian-tool:PROGRAM) that
// tree; one that is missing there is an error that says so.
// The environment names the files: MKINITRAMFS, BUSYBOX, DCFS_READELF,
// DCFS_SYSROOT and DYNAMIC (a dynamically linked program); HOST_SH_LAUNCHER
// runs the script with the declared host tools (DCFS_HOST_TOOLS), which have
// no cpio, as its whole PATH.
#include <sys/types.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::dcfs::RunScript;
using ::dcfs::ScriptNewDirectory;
using ::dcfs::ScriptOutcome;
using ::dcfs::ScriptPathFromEnv;
using ::dcfs::ScriptReadFile;
using ::dcfs::ScriptWriteFile;
using ::testing::HasSubstr;

constexpr std::string_view kLibraryDirectory = "/lib/x86_64-linux-gnu/";
constexpr std::string_view kTreeLibraries = "/usr/lib/x86_64-linux-gnu/";

class MkinitramfsTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(work_, ScriptNewDirectory("mkinitramfs"));
    ASSERT_THAT(ScriptWriteFile(work_ + "/init", ""), IsOk());
    ASSERT_THAT(ScriptWriteFile(work_ + "/cost_lib.sh", ""), IsOk());
    ASSERT_THAT(ScriptWriteFile(work_ + "/names.sh", ""), IsOk());
    ASSERT_THAT(ScriptWriteFile(work_ + "/testbin", "not an ELF file\n"),
                IsOk());
    // Under the work directory, for a path relative to it. Busybox under the
    // name `false` is a busybox, and a readelf, that fails.
    for (std::string_view name : {"busybox", "false"}) {
      ASSERT_THAT(syscalls::symlink(ScriptPathFromEnv("BUSYBOX"),
                                    absl::StrCat(work_, "/", name)),
                  IsOk());
    }
  }

  // A Debian tree of `program` (usr/bin/prog), with every versioned shared
  // library of the sysroot's glibc in it (each with `marker` appended, so
  // that a file of the archive can be told from the sysroot's) unless
  // `libraries` is false. Every library, not a fixed few: what a program
  // needs varies with the build (a sanitizer's runtime adds libresolv.so.2),
  // and a tree of a real Debian package carries all of its closure.
  static absl::StatusOr<std::string> MakeTree(
      const std::string &program_contents, bool libraries,
      std::string_view marker) {
    ASSIGN_OR_RETURN(std::string tree, ScriptNewDirectory("mkinitramfs_tree"));
    RETURN_IF_ERROR(ScriptWriteFile(tree + "/usr/bin/prog", program_contents));
    if (!libraries) return tree;
    std::string sysroot_libraries =
        absl::StrCat(ScriptPathFromEnv("DCFS_SYSROOT"), kLibraryDirectory);
    ASSIGN_OR_RETURN(std::vector<std::string> names,
                     ListDirectory(sysroot_libraries));
    for (const std::string &library : names) {
      // "libc.so" is a linker script and "libc.a" an archive: neither is
      // loaded, so only the names with a version after ".so" are libraries.
      if (!absl::StrContains(library, ".so.")) continue;
      ASSIGN_OR_RETURN(std::string bytes,
                       ScriptReadFile(sysroot_libraries + library));
      RETURN_IF_ERROR(
          ScriptWriteFile(absl::StrCat(tree, kTreeLibraries, library),
                          absl::StrCat(bytes, marker)));
    }
    return tree;
  }

  // Runs the script in the work directory, where it writes out.cpio.gz: the
  // unit mode with the test binary `program` and the pairs `data`.
  absl::StatusOr<ScriptOutcome> RunUnit(const std::string &program,
                                        const std::vector<std::string> &data) {
    std::vector<std::string> arguments = {"--unit",
                                          "out.cpio.gz",
                                          busybox_,
                                          work_ + "/init",
                                          work_ + "/cost_lib.sh",
                                          program,
                                          "-",
                                          ""};
    arguments.insert(arguments.end(), data.begin(), data.end());
    return RunWith(arguments);
  }
  absl::StatusOr<ScriptOutcome> RunEndToEnd() {
    std::string program = work_ + "/testbin";
    return RunWith({"out.cpio.gz", busybox_, program, program, program,
                    work_ + "/init", work_ + "/names.sh"});
  }
  absl::StatusOr<ScriptOutcome> RunWith(
      const std::vector<std::string> &arguments) {
    std::vector<std::pair<std::string, std::string>> environment = {
        {"DCFS_HOST_TOOLS", ScriptPathFromEnv("DCFS_HOST_TOOLS")},
        {"DCFS_READELF", readelf_},
        {"DCFS_SYSROOT", sysroot_}};
    RemoveAll(work_ + "/out.cpio.gz");
    std::vector<std::string> command = {ScriptPathFromEnv("MKINITRAMFS")};
    command.insert(command.end(), arguments.begin(), arguments.end());
    return RunScript(ScriptPathFromEnv("HOST_SH_LAUNCHER"), command,
                     {.directory = work_, .environment = environment});
  }
  // Runs the unit mode with the pair `tree`:debian-tool:usr/bin/prog.
  absl::StatusOr<ScriptOutcome> Run(const std::string &tree) {
    return RunUnit(work_ + "/testbin",
                   {absl::StrCat(tree, ":debian-tool:usr/bin/prog")});
  }

  // Expects a run to have failed with `why` and left no archive.
  void ExpectFailed(const absl::StatusOr<ScriptOutcome> &outcome,
                    std::string_view why) const {
    ASSERT_THAT(outcome, IsOk());
    EXPECT_NE(outcome->exit_code, 0) << outcome->output;
    EXPECT_THAT(outcome->output, HasSubstr(why));
    absl::StatusOr<off_t> size = FileSize(work_ + "/out.cpio.gz");
    EXPECT_TRUE(!size.ok() || *size == 0) << "an archive was left behind";
  }

  // Expects a run to have passed, with a file at each of `names`.
  void ExpectFiles(const absl::StatusOr<ScriptOutcome> &outcome,
                   const std::vector<std::string_view> &names) const {
    ASSERT_THAT(outcome, IsOk());
    ASSERT_EQ(outcome->exit_code, 0) << outcome->output;
    ASSERT_OK_AND_ASSIGN(std::string root, Unpack());
    for (std::string_view name : names) {
      EXPECT_THAT(FileSize(absl::StrCat(root, "/", name)), IsOk());
    }
  }

  // The archive unpacked under work/root; its path.
  absl::StatusOr<std::string> Unpack() const {
    ASSIGN_OR_RETURN(std::string root, ScriptNewDirectory("mkinitramfs_root"));
    std::string busybox = ScriptPathFromEnv("BUSYBOX");
    ASSIGN_OR_RETURN(
        ScriptOutcome unpacked,
        RunScript(busybox,
                  {"sh", "-c",
                   absl::StrCat("'", busybox, "' gzip -dc '", work_,
                                "/out.cpio.gz' | '", busybox, "' cpio -id")},
                  {.directory = root}));
    if (unpacked.exit_code != 0) {
      return InternalErrorBuilder() << "unpack: " << unpacked.output;
    }
    return root;
  }

  std::string work_;
  std::string busybox_ = "./busybox";
  std::string readelf_ = ScriptPathFromEnv("DCFS_READELF");
  std::string sysroot_ = ScriptPathFromEnv("DCFS_SYSROOT");
};

TEST_F(MkinitramfsTest, TheUnitArchiveHoldsTheTestAndItsHarness) {
  ExpectFiles(
      RunUnit(work_ + "/testbin", {}),
      {"init", "bin/busybox", "test/run", "test/args", "tests/cost_lib.sh"});
}

TEST_F(MkinitramfsTest, TheEndToEndArchiveHoldsTheDaemonAndTheScripts) {
  ExpectFiles(RunEndToEnd(), {"init", "bin/busybox", "bin/dcfs", "bin/testutil",
                              "tests/names.sh"});
}

// An empty archive once went into Bazel's cache as a good one.
TEST_F(MkinitramfsTest, AFailingCpioFailsBothModes) {
  busybox_ = "./false";
  ExpectFailed(RunUnit(work_ + "/testbin", {}),
               "building the initramfs failed");
  ExpectFailed(RunEndToEnd(), "building the initramfs failed");
}

TEST_F(MkinitramfsTest, ADynamicProgramsLibrariesAreTheSysroots) {
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome,
                       RunUnit(ScriptPathFromEnv("DYNAMIC"), {}));
  ASSERT_EQ(outcome.exit_code, 0) << outcome.output;
  ASSERT_OK_AND_ASSIGN(std::string root, Unpack());
  for (std::string_view name :
       {"/lib/x86_64-linux-gnu/libc.so.6", "/lib64/ld-linux-x86-64.so.2"}) {
    ASSERT_OK_AND_ASSIGN(std::string installed,
                         ScriptReadFile(absl::StrCat(root, "/usr", name)));
    ASSERT_OK_AND_ASSIGN(std::string by_link,
                         ScriptReadFile(absl::StrCat(root, name)));
    ASSERT_OK_AND_ASSIGN(std::string expected,
                         ScriptReadFile(absl::StrCat(sysroot_, name)));
    EXPECT_TRUE(installed == expected) << name << " is not the sysroot's";
    EXPECT_TRUE(by_link == expected) << name << " is not the sysroot's";
  }
}

// Not taken for a static program, which needs no library.
TEST_F(MkinitramfsTest, AFailingReadelfFails) {
  readelf_ = work_ + "/false";
  ExpectFailed(RunUnit(ScriptPathFromEnv("DYNAMIC"), {}),
               "mkinitramfs.sh: readelf failed on ");
}

TEST_F(MkinitramfsTest, ALibraryTheSysrootLacksIsNamed) {
  std::string whole = sysroot_ + "/lib/x86_64-linux-gnu/";
  ASSERT_OK_AND_ASSIGN(sysroot_, ScriptNewDirectory("thin"));
  for (std::string_view name : {"libc.so.6", "ld-linux-x86-64.so.2"}) {
    ASSERT_OK_AND_ASSIGN(std::string bytes,
                         ScriptReadFile(absl::StrCat(whole, name)));
    ASSERT_THAT(
        ScriptWriteFile(absl::StrCat(sysroot_, "/lib/x86_64-linux-gnu/", name),
                        bytes),
        IsOk());
    ASSERT_THAT(ScriptWriteFile(absl::StrCat(sysroot_, "/lib64/", name), bytes),
                IsOk());
  }
  ExpectFailed(RunUnit(ScriptPathFromEnv("DYNAMIC"), {}),
               "needs libm.so.6, not in the sysroot");
}

// A program of the tree that is not in the root is installed at its path of
// the tree (install -D makes its directories).
TEST_F(MkinitramfsTest, TheProgramIsInstalledAtItsDebianPath) {
  ASSERT_OK_AND_ASSIGN(
      std::string tree,
      MakeTree("a program that is not an ELF file\n", false, ""));
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, Run(tree));
  ASSERT_EQ(outcome.exit_code, 0) << outcome.output;
  ASSERT_OK_AND_ASSIGN(std::string root, Unpack());
  ASSERT_OK_AND_ASSIGN(std::string installed,
                       ScriptReadFile(root + "/usr/bin/prog"));
  EXPECT_EQ(installed, "a program that is not an ELF file\n");
}

// The libraries of a tree's program come from that tree: the archive's libc
// is the tree's (marked), not the sysroot's.
TEST_F(MkinitramfsTest, TheLibrariesComeFromTheTree) {
  ASSERT_OK_AND_ASSIGN(std::string program,
                       ScriptReadFile(ScriptPathFromEnv("DYNAMIC")));
  ASSERT_OK_AND_ASSIGN(std::string tree, MakeTree(program, true, "tree"));
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, Run(tree));
  ASSERT_EQ(outcome.exit_code, 0) << outcome.output;
  ASSERT_OK_AND_ASSIGN(std::string root, Unpack());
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
TEST_F(MkinitramfsTest, ALibraryTheTreeLacksIsAnErrorNamingTheTree) {
  ASSERT_OK_AND_ASSIGN(std::string program,
                       ScriptReadFile(ScriptPathFromEnv("DYNAMIC")));
  ASSERT_OK_AND_ASSIGN(std::string tree, MakeTree(program, false, ""));
  ASSERT_OK_AND_ASSIGN(ScriptOutcome outcome, Run(tree));
  EXPECT_THAT(outcome.output, HasSubstr("needs lib"));
  ExpectFailed(outcome, absl::StrCat("not in ", tree));
}

}  // namespace
}  // namespace dcfs
