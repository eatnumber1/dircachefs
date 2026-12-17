// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/unix_time_travel_link.h"

#include <fcntl.h>

#include <array>
#include <cstddef>
#include <cstring>
#include <memory>
#include <span>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/syscalls_extra.h"
#include "test/qemu/socket_io.h"
#include "test/qemu/time_travel_controller.h"

namespace dcfs {

absl::StatusOr<std::unique_ptr<UnixTimeTravelLink>> UnixTimeTravelLink::Create(
    FileDescriptor socket) {
  if (!socket.valid()) return absl::InvalidArgumentError("no socket");
  return std::unique_ptr<UnixTimeTravelLink>(
      new UnixTimeTravelLink(std::move(socket)));
}

UnixTimeTravelLink::UnixTimeTravelLink(FileDescriptor socket)
    : socket_(std::move(socket)) {}

absl::StatusOr<TimeTravelMessage> UnixTimeTravelLink::Receive() {
  std::array<std::byte, sizeof(TimeTravelMessage)> wire = {};
  RETURN_IF_ERROR(ReadMessage(socket_, wire));
  TimeTravelMessage message = {};
  std::memcpy(&message, wire.data(), wire.size());
  return message;
}

absl::Status UnixTimeTravelLink::Send(const TimeTravelMessage &message) {
  return WriteAll(socket_, std::as_bytes(std::span(&message, 1)));
}

absl::Status UnixTimeTravelLink::SendStartAck(
    const TimeTravelMessage &ack, std::span<const std::byte> shared_page) {
  ASSIGN_OR_RETURN(FileDescriptor shared, MemfdCreate("um-timetravel-shm", 0));
  RETURN_IF_ERROR(backing::BackingFtruncate(shared, shared_page.size()));
  ASSIGN_OR_RETURN(size_t written,
                   backing::BackingPwrite(shared, shared_page.data(),
                                          shared_page.size(), 0));
  if (written != shared_page.size()) {
    return absl::DataLossError("short write of the shared page");
  }
  ASSIGN_OR_RETURN(FileDescriptor log, syscalls::open("/dev/null", O_WRONLY));
  std::array<const FileDescriptor *, 2> fds = {&shared, &log};
  ASSIGN_OR_RETURN(size_t sent,
                   Sendmsg(socket_, std::as_bytes(std::span(&ack, 1)), fds));
  if (sent != sizeof ack) return absl::DataLossError("short START ACK");
  return absl::OkStatus();
}

}  // namespace dcfs
