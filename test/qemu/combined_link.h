// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The TimeTravelLink of a real run (row F1540, step 7a): Receive polls the
// time-travel socket, the vhost-user socket and the backend-request channel
// together. Device messages are handled inside it, by the VhostUserBlk, and
// it returns only a time-travel message, or the error that ends
// TimeTravelController::Run(): a device handler's, a socket's, or the
// guest's close of the time-travel socket.
#ifndef TEST_QEMU_COMBINED_LINK_H_
#define TEST_QEMU_COMBINED_LINK_H_

#include <cstddef>
#include <memory>
#include <span>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "test/qemu/time_travel_controller.h"
#include "test/qemu/unix_time_travel_link.h"
#include "test/qemu/unix_vhost_user_link.h"
#include "test/qemu/vhost_user_blk.h"

namespace dcfs {

// A vhost-user link made by UnixVhostUserLink::CreateListening has no
// connection until the guest makes it (virtio_uml connects after START): its
// listening socket is polled too, and the connection accepted as it comes.
class CombinedLink : public TimeTravelLink {
 public:
  // The controller owns this link, and the devices need the controller, so
  // each device is given after both exist: SetDevice. Disk i is
  // `vhost_user[i]`, which outlive the link. All disks share one controller:
  // their completions are on its one calendar, and its holds count across
  // them. InvalidArgument for a null link or none at all.
  static absl::StatusOr<std::unique_ptr<CombinedLink>> Create(
      std::unique_ptr<UnixTimeTravelLink> time_travel,
      const std::vector<UnixVhostUserLink *> &vhost_user);

  // The device of disk `index`, which outlives the link. Until it is set, a
  // message of that disk is FailedPrecondition. InvalidArgument for an index
  // with no disk.
  absl::Status SetDevice(std::size_t index, VhostUserBlk *device);

  // Receive also polls `interrupt`, which outlives the link, and returns
  // Cancelled as soon as it is readable, before it serves or reads anything
  // else. Null (the start) polls nothing more. A host that is told to stop
  // (SIGTERM through a signalfd) ends the blocked poll this way.
  void SetInterrupt(const FileDescriptor *interrupt) { interrupt_ = interrupt; }

  // A power cut: shuts the time-travel socket down both ways, so that the
  // guest's next read of it is end of file (kUmlDeadLinkPanic); the device
  // sockets stay open and served, so it dies on that link alone. Bytes of
  // the guest's may be unread here (a RUN's ACK, when its kick was served
  // first), which a close would turn into ECONNRESET on the guest's read;
  // the socket is closed only after the guest has exited, so it never is.
  // Receive then reads only the device sockets, takes one closed with I/O
  // in flight as the guest's exit, and returns Aborted once the guest has
  // closed every channel it opened.
  absl::Status PowerOff();

  // Blocks until a time-travel message arrives; handles every pending device
  // message first, disk by disk in index order (each disk's main socket,
  // then its backend channel), so a kick sent before the next time-travel
  // message is served before it, in an order that does not depend on timing.
  //
  // A device socket closed with no I/O in flight (VhostUserBlk::IoInFlight,
  // which counts the shared controller's work, so any disk's) is no error:
  // it is no longer polled. With I/O in flight, closing any device socket,
  // or the time-travel socket, is DataLoss. The time-travel socket closed
  // with none is OutOfRange, the end of the run.
  absl::StatusOr<TimeTravelMessage> Receive() override;
  absl::Status Send(const TimeTravelMessage &message) override;
  absl::Status SendStartAck(const TimeTravelMessage &ack,
                            std::span<const std::byte> shared_page) override;

 private:
  struct Disk {
    UnixVhostUserLink *link;
    VhostUserBlk *device = nullptr;
    bool main_closed = false;
    bool backend_closed = false;
  };

  CombinedLink(std::unique_ptr<UnixTimeTravelLink> time_travel,
               const std::vector<UnixVhostUserLink *> &vhost_user);

  std::vector<syscalls::PollEntry> PollEntries() const;
  // Accepts one waiting connection, or serves one pending device message;
  // false if there is neither.
  absl::StatusOr<bool> AcceptOrServe(
      std::span<const syscalls::PollEntry> entries);

  // The next time-travel message, or the end of the guest's socket.
  absl::StatusOr<TimeTravelMessage> ReceiveTimeTravel();

  // Handles one pending device message of `disk` if either channel has one;
  // false if neither does.
  absl::StatusOr<bool> ServeDevice(Disk &disk, bool main_ready,
                                   bool backend_ready) const;
  // Whether every disk the guest connected to has closed both its channels.
  bool GuestGone() const;
  // Whether a channel's read `status` is the guest's end of it.
  bool Closed(const absl::Status &status) const;

  // Whether any disk's device has I/O in flight.
  bool AnyIoInFlight() const;

  std::unique_ptr<UnixTimeTravelLink> time_travel_;
  std::vector<Disk> disks_;
  const FileDescriptor *interrupt_ = nullptr;
  bool powered_off_ = false;
};

}  // namespace dcfs

#endif  // TEST_QEMU_COMBINED_LINK_H_
