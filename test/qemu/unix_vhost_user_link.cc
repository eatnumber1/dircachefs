// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/unix_vhost_user_link.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "test/qemu/socket_io.h"
#include "test/qemu/vhost_user_blk.h"
#include "test/qemu/vhost_user_blk_wire.h"

namespace dcfs {
namespace {

// struct vhost_user_header: request, flags and the payload's size, packed.
constexpr std::size_t kHeaderBytes = 12;
constexpr std::size_t kFlagsAt = 4;
constexpr std::size_t kSizeAt = 8;

constexpr char kNotConnected[] = "the guest has not connected yet";

// Reads the header (taking descriptors with it when `fds` is not null), then
// the payload.
absl::StatusOr<VhostUserMessage> ReadMessageOn(
    const FileDescriptor &socket, std::vector<FileDescriptor> *fds) {
  std::array<std::byte, kHeaderBytes> header = {};
  if (fds == nullptr) {
    RETURN_IF_ERROR(ReadMessage(socket, header));
  } else {
    ASSIGN_OR_RETURN(
        syscalls::ReceivedMessage first,
        syscalls::recvmsg(socket, header, UnixVhostUserLink::kMaxFds));
    *fds = std::move(first.fds);
    if (first.size == 0) return absl::OutOfRangeError("peer closed");
    RETURN_IF_ERROR(ReadRest(socket, std::span(header).subspan(first.size)));
  }
  VhostUserMessage message;
  message.request = LoadLe<std::uint32_t>(header, 0);
  message.flags = LoadLe<std::uint32_t>(header, kFlagsAt);
  std::uint32_t size = LoadLe<std::uint32_t>(header, kSizeAt);
  if (size > UnixVhostUserLink::kMaxPayloadBytes) {
    return absl::InvalidArgumentError(
        absl::StrCat("a payload of ", size, " bytes is over the limit"));
  }
  message.payload.resize(size);
  RETURN_IF_ERROR(ReadRest(socket, message.payload));
  return message;
}

absl::Status Write(const FileDescriptor &socket,
                   const VhostUserMessage &message) {
  std::vector<std::byte> wire(kHeaderBytes + message.payload.size());
  StoreLe<std::uint32_t>(wire, 0, message.request);
  StoreLe<std::uint32_t>(wire, kFlagsAt, message.flags);
  StoreLe<std::uint32_t>(wire, kSizeAt,
                         static_cast<std::uint32_t>(message.payload.size()));
  if (!message.payload.empty()) {
    std::ranges::copy(message.payload, wire.begin() + kHeaderBytes);
  }
  return WriteAll(socket, wire);
}

}  // namespace

absl::StatusOr<std::unique_ptr<UnixVhostUserLink>> UnixVhostUserLink::Create(
    FileDescriptor socket) {
  if (!socket.valid()) return absl::InvalidArgumentError("no socket");
  return std::unique_ptr<UnixVhostUserLink>(
      new UnixVhostUserLink(std::move(socket), FileDescriptor()));
}

absl::StatusOr<std::unique_ptr<UnixVhostUserLink>>
UnixVhostUserLink::CreateListening(FileDescriptor listener) {
  if (!listener.valid()) return absl::InvalidArgumentError("no listener");
  return std::unique_ptr<UnixVhostUserLink>(
      new UnixVhostUserLink(FileDescriptor(), std::move(listener)));
}

UnixVhostUserLink::UnixVhostUserLink(FileDescriptor socket,
                                     FileDescriptor listener)
    : socket_(std::move(socket)), listener_(std::move(listener)) {}

absl::Status UnixVhostUserLink::AcceptConnection() {
  if (!listener_.valid()) {
    return absl::FailedPreconditionError("no listening socket to accept on");
  }
  ASSIGN_OR_RETURN(socket_, Accept4(listener_, 0));
  listener_ = FileDescriptor();
  return absl::OkStatus();
}

absl::StatusOr<VhostUserMessage> UnixVhostUserLink::ReceiveMessage() {
  if (!connected()) return absl::FailedPreconditionError(kNotConnected);
  std::vector<FileDescriptor> fds;
  ASSIGN_OR_RETURN(VhostUserMessage message, ReadMessageOn(socket_, &fds));
  message.fds = DescriptorNumbers(fds);
  for (FileDescriptor &fd : fds) {
    if (message.request == kVhostUserSetSlaveReqFd && !backend_.has_value()) {
      backend_ = std::move(fd);
    } else {
      held_.push_back(std::move(fd));
    }
  }
  return message;
}

absl::StatusOr<VhostUserMessage> UnixVhostUserLink::ReceiveBackendMessage() {
  if (!backend_.has_value()) {
    return absl::FailedPreconditionError("no backend-request channel yet");
  }
  return ReadMessageOn(*backend_, nullptr);
}

absl::Status UnixVhostUserLink::Reply(const VhostUserMessage &message) {
  if (!connected()) return absl::FailedPreconditionError(kNotConnected);
  if (!message.fds.empty()) {
    return absl::InvalidArgumentError("the device sends no descriptors");
  }
  return Write(socket_, message);
}

absl::Status UnixVhostUserLink::SendBackendRequest(
    const VhostUserMessage &message) {
  if (!backend_.has_value()) {
    return absl::FailedPreconditionError("no backend-request channel yet");
  }
  if (!message.fds.empty()) {
    return absl::InvalidArgumentError("the device sends no descriptors");
  }
  return Write(*backend_, message);
}

}  // namespace dcfs
