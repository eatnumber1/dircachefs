// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/combined_link.h"

#include <poll.h>
#include <sys/poll.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "test/qemu/time_travel_message.h"
#include "test/qemu/unix_time_travel_link.h"
#include "test/qemu/unix_vhost_user_link.h"
#include "test/qemu/vhost_user_blk.h"

namespace dcfs {
namespace {

// The poll's entries: the time-travel socket, then each disk's main socket,
// backend channel and listener.
constexpr std::size_t kEntriesPerDisk = 3;
constexpr std::size_t MainAt(std::size_t disk) {
  return 1 + (kEntriesPerDisk * disk);
}
constexpr std::size_t BackendAt(std::size_t disk) { return MainAt(disk) + 1; }
constexpr std::size_t ListenerAt(std::size_t disk) { return MainAt(disk) + 2; }

// shutdown(2)'s `how` for SHUT_RDWR (bits/socket.h: SHUT_RD, SHUT_WR,
// SHUT_RDWR are 0, 1, 2), spelled as uml_time_travel_host_main.cc spells
// SHUT_WR, so that the file needs no socket header for it.
constexpr int kShutReadWrite = 2;

bool Ready(const syscalls::PollEntry &entry) {
  constexpr std::int16_t kReady = POLLIN | POLLHUP | POLLERR;
  return (entry.revents & kReady) != 0;
}

absl::Status ClosedWithIoInFlight() {
  return absl::DataLossError("device socket closed with I/O in flight");
}

}  // namespace

absl::StatusOr<std::unique_ptr<CombinedLink>> CombinedLink::Create(
    std::unique_ptr<UnixTimeTravelLink> time_travel,
    const std::vector<UnixVhostUserLink *> &vhost_user) {
  if (time_travel == nullptr || vhost_user.empty() ||
      absl::c_linear_search(vhost_user, nullptr)) {
    return absl::InvalidArgumentError("null link, or no disk");
  }
  return std::unique_ptr<CombinedLink>(
      new CombinedLink(std::move(time_travel), vhost_user));
}

CombinedLink::CombinedLink(std::unique_ptr<UnixTimeTravelLink> time_travel,
                           const std::vector<UnixVhostUserLink *> &vhost_user)
    : time_travel_(std::move(time_travel)) {
  for (UnixVhostUserLink *link : vhost_user) disks_.push_back({.link = link});
}

absl::Status CombinedLink::SetDevice(std::size_t index, VhostUserBlk *device) {
  if (index >= disks_.size()) {
    return absl::InvalidArgumentError(
        absl::StrCat("disk ", index, " of ", disks_.size()));
  }
  disks_[index].device = device;
  return absl::OkStatus();
}

bool CombinedLink::AnyIoInFlight() const {
  return absl::c_any_of(disks_, [](const Disk &disk) {
    return disk.device != nullptr && disk.device->IoInFlight();
  });
}

absl::Status CombinedLink::PowerOff() {
  powered_off_ = true;
  return Shutdown(time_travel_->connection(), kShutReadWrite);
}

// Both channels: a guest's exit closes both, and each is read to its end
// whatever order the poll reports them in, so that an end with I/O in
// flight is judged (ServeDevice) on every path, not on the race.
bool CombinedLink::GuestGone() const {
  return absl::c_all_of(disks_, [](const Disk &disk) {
    return !disk.link->connected() ||
           (disk.main_closed &&
            (disk.backend_closed || disk.link->backend() == nullptr));
  });
}

// A device channel's end. After the cut a guest that exits may leave
// replies of the device unread (a kick's, a call), and then the device's
// read is ECONNRESET, not end of file (Linux v6.18 net/unix/af_unix.c:
// unix_release_sock sets it on the peer when the closing socket's queue is
// not empty, and unix_stream_read_generic returns it): that too is the
// guest's exit, so the end does not depend on whether the guest read the
// reply before it exited.
bool CombinedLink::Closed(const absl::Status &status) const {
  if (absl::IsOutOfRange(status)) return true;
  absl::StatusOr<int> error = GetErrnoFromStatus(status);
  return powered_off_ && error.ok() && *error == ECONNRESET;
}

std::vector<syscalls::PollEntry> CombinedLink::PollEntries() const {
  std::vector<syscalls::PollEntry> entries;
  entries.push_back({.fd = powered_off_
                               ? absl::optional_ref<const FileDescriptor>()
                               : time_travel_->connection(),
                     .events = POLLIN});
  for (const Disk &disk : disks_) {
    entries.push_back({.fd = disk.main_closed || !disk.link->connected()
                                 ? absl::optional_ref<const FileDescriptor>()
                                 : disk.link->connection(),
                       .events = POLLIN});
    entries.push_back(
        {.fd = disk.backend_closed || disk.link->backend() == nullptr
                   ? absl::optional_ref<const FileDescriptor>()
                   : *disk.link->backend(),
         .events = POLLIN});
    entries.push_back({.fd = disk.link->listener() == nullptr
                                 ? absl::optional_ref<const FileDescriptor>()
                                 : *disk.link->listener(),
                       .events = POLLIN});
  }
  // Last, after the disks' entries.
  entries.push_back({.fd = interrupt_ == nullptr
                               ? absl::optional_ref<const FileDescriptor>()
                               : *interrupt_,
                     .events = POLLIN});
  return entries;
}

absl::StatusOr<bool> CombinedLink::AcceptOrServe(
    std::span<const syscalls::PollEntry> entries) {
  // The guest connects to a device late (after START), and to the devices in
  // any order: a connection is taken as it comes, before any message of it
  // is served.
  for (std::size_t i = 0; i < disks_.size(); ++i) {
    if (Ready(entries[ListenerAt(i)])) {
      RETURN_IF_ERROR(disks_[i].link->AcceptConnection());
      return true;
    }
  }
  // A message at a time, and then the poll is made again: the handler may
  // have changed what is open. The lowest disk goes first, so that the order
  // is fixed.
  for (std::size_t i = 0; i < disks_.size(); ++i) {
    ASSIGN_OR_RETURN(bool served,
                     ServeDevice(disks_[i], Ready(entries[MainAt(i)]),
                                 Ready(entries[BackendAt(i)])));
    if (served) return true;
  }
  return false;
}

absl::StatusOr<TimeTravelMessage> CombinedLink::Receive() {
  for (;;) {
    if (powered_off_ && GuestGone()) {
      return absl::AbortedError("the power was cut, and the guest has exited");
    }
    std::vector<syscalls::PollEntry> entries = PollEntries();
    RETURN_IF_ERROR(syscalls::poll(entries, absl::InfiniteDuration()).status());
    // First: a guest that died with the host's stop pending must not be
    // reported as the failure it caused.
    if (Ready(entries.back())) return absl::CancelledError("interrupted");
    ASSIGN_OR_RETURN(bool progressed, AcceptOrServe(entries));
    if (progressed) continue;
    if (Ready(entries[0])) return ReceiveTimeTravel();
  }
}

absl::StatusOr<TimeTravelMessage> CombinedLink::ReceiveTimeTravel() {
  absl::StatusOr<TimeTravelMessage> message = time_travel_->Receive();
  // The guest closing the socket is the clean end of a run only when it has
  // nothing in the devices: otherwise it left I/O unfinished.
  if (absl::IsOutOfRange(message.status()) && AnyIoInFlight()) {
    message =
        absl::DataLossError("time-travel socket closed with I/O in flight");
  }
  return message;
}

absl::StatusOr<bool> CombinedLink::ServeDevice(Disk &disk, bool main_ready,
                                               bool backend_ready) const {
  if (!main_ready && !backend_ready) return false;
  if (disk.device == nullptr) {
    return absl::FailedPreconditionError("a device message with no device");
  }
  // The main socket goes first so that the order is fixed; the guest has no
  // backend reply and a main message pending at once (it replies, then
  // asks).
  if (main_ready) {
    absl::StatusOr<VhostUserMessage> message = disk.link->ReceiveMessage();
    if (Closed(message.status())) {
      // The guest closes the device's sockets when it is done with them, with
      // nothing in the device; with I/O in flight it has left some behind,
      // unless the power was cut under it.
      if (!powered_off_ && disk.device->IoInFlight()) {
        return ClosedWithIoInFlight();
      }
      disk.main_closed = true;
      return true;
    }
    RETURN_IF_ERROR(message.status());
    RETURN_IF_ERROR(disk.device->HandleMessage(*message));
    return true;
  }
  absl::StatusOr<VhostUserMessage> reply = disk.link->ReceiveBackendMessage();
  if (Closed(reply.status())) {
    if (!powered_off_ && disk.device->IoInFlight()) {
      return ClosedWithIoInFlight();
    }
    disk.backend_closed = true;
    return true;
  }
  RETURN_IF_ERROR(reply.status());
  RETURN_IF_ERROR(disk.device->HandleBackendReply(*reply));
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
