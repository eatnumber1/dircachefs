// SPDX-License-Identifier: MIT
// lane_rootfs_extract as a program (lane_rootfs_extract_main.cc): its flags,
// its output and exit codes, and a script run from the tree it unpacked.
// The guest runs the test as root, so the "user" is root here.
#include <fcntl.h>
#include <sys/wait.h>

#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/subprocess.h"
#include "dcfs/syscalls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "third_party/debian/sha256.h"
#include "third_party/debian/testonly/tar_builder.h"

namespace dcfs::lane_rootfs {
namespace {

using ::dcfs::tar_tree::TarBuilder;
using ::testing::Eq;
using ::testing::HasSubstr;

constexpr char kMain[] = "/test/data/lane_rootfs_extract_static";

absl::Status WriteFile(const std::string &path, std::string_view text) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644));
  return syscalls::write(fd, text.data(), text.size()).status();
}

TEST(LaneRootfsExtractMain, PrintsTheDirectoryAndTheScriptRunsFromIt) {
  const char *tmp = std::getenv("TEST_TMPDIR");
  ASSERT_NE(tmp, nullptr);
  // The guest's test directory is fresh and goes with the guest.
  const std::string dir = absl::StrCat(tmp, "/main.", syscalls::getpid());
  ASSERT_TRUE(syscalls::mkdir(dir, 0755).ok());
  const std::string tar = TarBuilder()
                              .Mode(0755)
                              .Dir("bin")
                              .File("bin/hello", "#!/bin/sh\necho hello\n")
                              .Finish();
  const std::string hash = sha256::Hex(tar);
  ASSERT_TRUE(WriteFile(dir + "/in.tar", tar).ok());
  ASSERT_TRUE(WriteFile(dir + "/in.tar.sha256", hash + "  in.tar\n").ok());

  const std::vector<std::string> argv = {
      "lane_rootfs_extract", "--tar=" + dir + "/in.tar",
      "--sha256=" + dir + "/in.tar.sha256", "--cache_root=" + dir + "/cache"};
  absl::StatusOr<ProgramRun> run = RunProgram(kMain, argv, Capture::kStdout);
  ASSERT_TRUE(run.ok()) << run.status();
  EXPECT_TRUE(WIFEXITED(run->wait_status));
  EXPECT_THAT(WEXITSTATUS(run->wait_status), Eq(0));
  const std::string root = dir + "/cache/" + hash + "-v1";
  EXPECT_EQ(run->output, root + "\n");

  absl::StatusOr<ProgramRun> hello =
      RunProgram("/bin/sh", {{"sh", root + "/bin/hello"}}, Capture::kStdout);
  ASSERT_TRUE(hello.ok()) << hello.status();
  EXPECT_EQ(hello->output, "hello\n");

  // A bad tar is exit 1; no flags is a usage error, 2.
  ASSERT_TRUE(WriteFile(dir + "/in.tar.sha256", std::string(64, 'a')).ok());
  absl::StatusOr<ProgramRun> bad = RunProgram(
      kMain,
      {{"lane_rootfs_extract", "--tar=" + dir + "/in.tar",
        "--sha256=" + dir + "/in.tar.sha256", "--cache_root=" + dir + "/c2"}},
      Capture::kOutput);
  ASSERT_TRUE(bad.ok()) << bad.status();
  EXPECT_EQ(WEXITSTATUS(bad->wait_status), 1);
  EXPECT_THAT(bad->output, HasSubstr("differs"));
  absl::StatusOr<ProgramRun> usage =
      RunProgram(kMain, {{"lane_rootfs_extract"}}, Capture::kNothing);
  ASSERT_TRUE(usage.ok()) << usage.status();
  EXPECT_EQ(WEXITSTATUS(usage->wait_status), 2);
}

}  // namespace
}  // namespace dcfs::lane_rootfs
