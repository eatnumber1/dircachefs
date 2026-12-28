// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// PassthroughRegistrar by itself, against the kernel's own refusals. What an
// open is answered after one is dir_cache_fs_open_test.cc's.
#include "dcfs/passthrough_registrar.h"

#include <fcntl.h>

#include <optional>
#include <string_view>

#include "absl/base/log_severity.h"
#include "absl/log/scoped_mock_log.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::_;
using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::InSequence;

class PassthroughRegistrarTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(unmounted_, BackingOpenat(DirFd::kCwd, "/dev/fuse",
                                                   O_RDWR | O_CLOEXEC));
    ASSERT_OK_AND_ASSIGN(
        file_, BackingOpenat(DirFd::kCwd, "/dev/null", O_RDONLY | O_CLOEXEC));
  }

  void ExpectLine(std::string_view text) {
    EXPECT_CALL(log_, Log(absl::LogSeverity::kInfo, _, HasSubstr(text)));
  }

  // A FUSE device with no connection: it refuses a registration with EPERM, as
  // one whose connection has passthrough off does.
  FileDescriptor unmounted_;
  // No FUSE device: it refuses one with ENOTTY.
  FileDescriptor file_;
  // Any line that no test expects fails it.
  absl::ScopedMockLog log_{absl::MockLogDefault::kDisallowUnexpected};
  PassthroughRegistrar registrar_;
};

TEST_F(PassthroughRegistrarTest, AConnectionWithPassthroughOffIsAskedOnce) {
  ExpectLine("left FUSE passthrough off");
  log_.StartCapturingLogs();
  registrar_.set_device(unmounted_);
  EXPECT_THAT(registrar_.Register(file_), Eq(std::nullopt));
  // This one would refuse for another reason, and be told of.
  registrar_.set_device(file_);
  EXPECT_THAT(registrar_.Register(file_), Eq(std::nullopt));
}

TEST_F(PassthroughRegistrarTest, ARefusedFileIsToldOfOnceAndTheNextAskedFor) {
  {
    InSequence in_order;
    ExpectLine("refused passthrough for a backing file");
    ExpectLine("left FUSE passthrough off");
  }
  log_.StartCapturingLogs();
  registrar_.set_device(file_);
  EXPECT_THAT(registrar_.Register(file_), Eq(std::nullopt));
  EXPECT_THAT(registrar_.Register(file_), Eq(std::nullopt));
  registrar_.set_device(unmounted_);
  EXPECT_THAT(registrar_.Register(file_), Eq(std::nullopt));
}

}  // namespace
}  // namespace dcfs
