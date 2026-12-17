// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/combined_link.h"

#include <poll.h>
#include <sys/poll.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "test/qemu/time_travel_controller.h"
#include "test/qemu/unix_time_travel_link.h"
#include "test/qemu/unix_vhost_user_link.h"
#include "test/qemu/vhost_user_blk.h"

namespace dcfs {
namespace {

absl::Status ClosedWithIoInFlight() {
  return absl::DataLossError("device socket closed with I/O in flight");
}

}  // namespace

absl::StatusOr<std::unique_ptr<CombinedLink>> CombinedLink::Create(
    std::unique_ptr<UnixTimeTravelLink> time_travel,
    UnixVhostUserLink *vhost_user) {
  if (time_travel == nullptr || vhost_user == nullptr) {
    return absl::InvalidArgumentError("null link");
  }
  return std::unique_ptr<CombinedLink>(
      new CombinedLink(std::move(time_travel), vhost_user));
}

CombinedLink::CombinedLink(std::unique_ptr<UnixTimeTravelLink> time_travel,
                           UnixVhostUserLink *vhost_user)
    : time_travel_(std::move(time_travel)), vhost_user_(vhost_user) {}

absl::StatusOr<TimeTravelMessage> CombinedLink::Receive() {
  constexpr std::int16_t kReady = POLLIN | POLLHUP | POLLERR;
  constexpr std::size_t kChannels = 4;
  constexpr std::size_t kListener = 3;
  for (;;) {
    std::array<syscalls::PollEntry, kChannels> entries = {{
        {.fd = time_travel_->connection(), .events = POLLIN},
        {.fd = main_closed_ || !vhost_user_->connected()
                   ? absl::optional_ref<const FileDescriptor>()
                   : vhost_user_->connection(),
         .events = POLLIN},
        {.fd = backend_closed_ || vhost_user_->backend() == nullptr
                   ? absl::optional_ref<const FileDescriptor>()
                   : *vhost_user_->backend(),
         .events = POLLIN},
        {.fd = vhost_user_->listener() == nullptr
                   ? absl::optional_ref<const FileDescriptor>()
                   : *vhost_user_->listener(),
         .events = POLLIN},
    }};
    RETURN_IF_ERROR(syscalls::poll(entries, absl::InfiniteDuration()).status());
    // The guest connects to the device late (after START): the connection
    // is taken as it comes, before any message of it is served.
    if ((entries[kListener].revents & kReady) != 0) {
      RETURN_IF_ERROR(vhost_user_->AcceptConnection());
      continue;
    }
    ASSIGN_OR_RETURN(bool served,
                     ServeDevice((entries[1].revents & kReady) != 0,
                                 (entries[2].revents & kReady) != 0));
    if (served) continue;
    if ((entries[0].revents & kReady) != 0) return ReceiveTimeTravel();
  }
}

absl::StatusOr<TimeTravelMessage> CombinedLink::ReceiveTimeTravel() {
  absl::StatusOr<TimeTravelMessage> message = time_travel_->Receive();
  // The guest closing the socket is the clean end of a run only when it has
  // nothing in the device: otherwise it left I/O unfinished.
  if (absl::IsOutOfRange(message.status()) && device_ != nullptr &&
      device_->IoInFlight()) {
    return absl::DataLossError("time-travel socket closed with I/O in flight");
  }
  return message;
}

absl::StatusOr<bool> CombinedLink::ServeDevice(bool main_ready,
                                               bool backend_ready) {
  if (!main_ready && !backend_ready) return false;
  if (device_ == nullptr) {
    return absl::FailedPreconditionError("a device message with no device");
  }
  // A message at a time, and then the poll is made again: the handler may
  // have changed what is open. The main socket goes first so that the order
  // is fixed; the guest has no backend reply and a main message pending at
  // once (it replies, then asks).
  if (main_ready) {
    absl::StatusOr<VhostUserMessage> message = vhost_user_->ReceiveMessage();
    if (absl::IsOutOfRange(message.status())) {
      // The guest closes the device's sockets when it is done with them, with
      // nothing in the device; with I/O in flight it has left some behind.
      if (device_->IoInFlight()) return ClosedWithIoInFlight();
      main_closed_ = true;
      return true;
    }
    RETURN_IF_ERROR(message.status());
    RETURN_IF_ERROR(device_->HandleMessage(*message));
    return true;
  }
  absl::StatusOr<VhostUserMessage> reply = vhost_user_->ReceiveBackendMessage();
  if (absl::IsOutOfRange(reply.status())) {
    if (device_->IoInFlight()) return ClosedWithIoInFlight();
    backend_closed_ = true;
    return true;
  }
  RETURN_IF_ERROR(reply.status());
  RETURN_IF_ERROR(device_->HandleBackendReply(*reply));
  return true;
}

absl::Status CombinedLink::Send(const TimeTravelMessage &message) {
  return time_travel_->Send(message);
}

absl::Status CombinedLink::SendStartAck(
    const TimeTravelMessage &ack, std::span<const std::byte> shared_page) {
  return time_travel_->SendStartAck(ack, shared_page);
}

}  // namespace dcfs
