// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/syslog_receiver.h"

#include <sys/types.h>

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/memory/memory.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/process.h"
#include "bedrock/testonly/syscalls_extra.h"

namespace dcfs {
namespace {

constexpr std::string_view kEnd = "the end of the log";

}  // namespace

absl::StatusOr<std::unique_ptr<SyslogReceiver>> SyslogReceiver::Start(
    std::string_view path) {
  // The daemons of a test run as other users too.
  constexpr mode_t kEveryUser = 0666;
  ASSIGN_OR_RETURN(FileDescriptor socket, BoundUnixDatagramSocket(path));
  RETURN_IF_ERROR(syscalls::chmod(path, kEveryUser));
  auto receiver = absl::WrapUnique(new SyslogReceiver(std::move(socket), path));
  receiver->thread_ = std::thread(
      [self = receiver.get()] { self->received_ = self->Receive(); });
  return receiver;
}

SyslogReceiver::~SyslogReceiver() {
  if (!thread_.joinable()) return;
  if (absl::Status status = Finish().status(); !status.ok()) {
    LOG(ERROR) << "receiving the log: " << status;
  }
}

absl::StatusOr<std::vector<std::string>> SyslogReceiver::Finish() {
  absl::Status sent = SendEnd();
  if (!sent.ok()) {
    given_up_ = true;
    sent.Update(syscalls::shutdown(socket_, SHUT_RD));
  }
  thread_.join();
  RETURN_IF_ERROR(sent);
  RETURN_IF_ERROR(received_);
  RETURN_IF_ERROR(syscalls::shutdown(socket_, SHUT_RD));
  return std::move(messages_);
}

absl::Status SyslogReceiver::SendEnd() const {
  ASSIGN_OR_RETURN(FileDescriptor socket, ConnectUnixDatagram(path_));
  return syscalls::send(socket, kEnd.data(), kEnd.size(), MSG_NOSIGNAL)
      .status();
}

absl::Status SyslogReceiver::Receive() {
  // chosen: syslog(3) and dcfs send less.
  constexpr size_t kLongest = 8192;
  std::array<char, kLongest> buffer = {};
  while (true) {
    ASSIGN_OR_RETURN(size_t size,
                     BackingRead(socket_, buffer.data(), buffer.size()));
    std::string_view message(buffer.data(), size);
    // A socket that has ended reads as an empty message does.
    if (message == kEnd || (message.empty() && given_up_)) {
      return absl::OkStatus();
    }
    messages_.emplace_back(message);
  }
}

}  // namespace dcfs
