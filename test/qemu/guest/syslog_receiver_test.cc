// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/syslog_receiver.h"

#include <sys/socket.h>
#include <sys/un.h>

#include <cerrno>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::IsEmpty;

// A daemon's end of the log at `path`.
absl::StatusOr<FileDescriptor> ConnectedTo(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor socket,
                   syscalls::socket(AF_UNIX, SOCK_DGRAM, 0));
  sockaddr_un address = {};
  address.sun_family = AF_UNIX;
  path.copy(address.sun_path, sizeof(address.sun_path) - 1);
  RETURN_IF_ERROR(syscalls::connect(
      socket, reinterpret_cast<const sockaddr &>(address), sizeof(address)));
  return socket;
}

absl::Status Send(const FileDescriptor &socket, std::string_view message) {
  return syscalls::send(socket, message.data(), message.size(), MSG_NOSIGNAL)
      .status();
}

class SyslogReceiverTest : public testing::Test {
 protected:
  // Not in testing::TempDir(): in the sandbox of a CI runner its path is
  // longer than a socket's may be (sun_path holds 107 bytes).
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(dir_, MakeTempDirectory("/tmp", "syslog"));
    path_ = absl::StrCat(dir_, "/log");
  }
  void TearDown() override {
    if (!dir_.empty()) RemoveAll(dir_);
  }
  std::string dir_;
  std::string path_;
};

TEST_F(SyslogReceiverTest, FinishReturnsAllThatWasSentAndEndsTheSocket) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<SyslogReceiver> receiver,
                       SyslogReceiver::Start(path_));
  ASSERT_OK_AND_ASSIGN(FileDescriptor daemon, ConnectedTo(path_));
  // More than the socket holds at a time (net.unix.max_dgram_qlen).
  constexpr int kMessages = 1000;
  std::vector<std::string> sent;
  for (int i = 0; i < kMessages; ++i) {
    sent.push_back(absl::StrCat("<30>message ", i));
    ASSERT_THAT(Send(daemon, sent.back()), IsOk());
  }
  EXPECT_THAT(receiver->Finish(), IsOkAndHolds(ElementsAreArray(sent)));
  EXPECT_EQ(StatusToErrno(Send(daemon, "late")), EPIPE);
}

// A socket that has ended reads as an empty message does.
TEST_F(SyslogReceiverTest, AnEmptyMessageIsNotTheEnd) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<SyslogReceiver> receiver,
                       SyslogReceiver::Start(path_));
  ASSERT_OK_AND_ASSIGN(FileDescriptor daemon, ConnectedTo(path_));
  ASSERT_THAT(Send(daemon, ""), IsOk());
  ASSERT_THAT(Send(daemon, "more"), IsOk());
  EXPECT_THAT(receiver->Finish(), IsOkAndHolds(ElementsAre("", "more")));
}

TEST_F(SyslogReceiverTest, AReceiverThatNobodyFinishedEndsItsSocket) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<SyslogReceiver> receiver,
                       SyslogReceiver::Start(path_));
  ASSERT_OK_AND_ASSIGN(FileDescriptor daemon, ConnectedTo(path_));
  receiver.reset();
  EXPECT_EQ(StatusToErrno(Send(daemon, "late")), ECONNREFUSED);
}

// A daemon that connects now logs nothing, whatever it has to say.
TEST_F(SyslogReceiverTest, APathWithNoReceiverIsAnError) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<SyslogReceiver> receiver,
                       SyslogReceiver::Start(path_));
  ASSERT_THAT(syscalls::unlink(path_), IsOk());
  EXPECT_THAT(receiver->Finish(), StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(SyslogReceiverTest, ASecondReceiverOfThePathIsRefused) {
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<SyslogReceiver> receiver,
                       SyslogReceiver::Start(path_));
  EXPECT_EQ(StatusToErrno(SyslogReceiver::Start(path_).status()), EADDRINUSE);
  EXPECT_THAT(receiver->Finish(), IsOkAndHolds(IsEmpty()));
}

}  // namespace
}  // namespace dcfs
