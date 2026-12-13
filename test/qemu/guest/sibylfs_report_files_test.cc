// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// sibylfs_report's reading of its files (guest/sibylfs_report_files.h): a
// guest test, because the files are read through the syscalls:: wrappers.
#include "test/qemu/guest/sibylfs_report_files.h"

#include <string>

#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/sibylfs_report.h"

namespace dcfs::testonly {
namespace {

class SibylfsFilesTest : public testing::Test {};

TEST_F(SibylfsFilesTest, AMissingFileIsEmpty) {
  absl::StatusOr<std::string> file = ReadOrEmpty("/nonexistent/file");
  ASSERT_TRUE(file.ok());
  EXPECT_EQ(*file, "");
}

TEST_F(SibylfsFilesTest, AFileIsReadWhole) {
  absl::StatusOr<std::string> file = ReadOrEmpty("/proc/self/comm");
  ASSERT_TRUE(file.ok());
  EXPECT_FALSE(file->empty());
}

TEST_F(SibylfsFilesTest, ADirectoryIsAnErrorNotEmpty) {
  EXPECT_FALSE(ReadOrEmpty("/").ok());
}

TEST_F(SibylfsFilesTest, AnUnreadableFileMapsTo3) {
  EXPECT_EQ(SibylfsExitStatus(
                ReportFromFiles("dcfs", "ext4", "/", "/nonexistent", "")),
            3);
}

}  // namespace
}  // namespace dcfs::testonly
