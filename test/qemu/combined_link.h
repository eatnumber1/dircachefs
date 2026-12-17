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

#include "absl/status/status.h"
#include "absl/status/statusor.h"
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
  // The controller owns this link, and the device needs the controller, so
  // the device is given after both exist: SetDevice. `vhost_user` outlives
  // the link. InvalidArgument for a null argument.
  static absl::StatusOr<std::unique_ptr<CombinedLink>> Create(
      std::unique_ptr<UnixTimeTravelLink> time_travel,
      UnixVhostUserLink *vhost_user);

  // `device` outlives the link. Until it is set, a device message is
  // FailedPrecondition.
  void SetDevice(VhostUserBlk *device) { device_ = device; }

  // Blocks until a time-travel message arrives; handles every pending device
  // message first (the main socket, then the backend channel), so a kick the
  // guest sent before its next time-travel message is served before it.
  //
  // The guest closing the vhost-user socket or the backend channel with no
  // I/O in flight (VhostUserBlk::IoInFlight) is not an error: that socket is
  // no longer polled, and the time-travel socket ends the run (OutOfRange).
  // With I/O in flight, closing either device socket, or the time-travel
  // socket, is DataLoss: the guest left I/O unfinished.
  absl::StatusOr<TimeTravelMessage> Receive() override;
  absl::Status Send(const TimeTravelMessage &message) override;
  absl::Status SendStartAck(const TimeTravelMessage &ack,
                            std::span<const std::byte> shared_page) override;

 private:
  CombinedLink(std::unique_ptr<UnixTimeTravelLink> time_travel,
               UnixVhostUserLink *vhost_user);

  // The next time-travel message, or the end of the guest's socket.
  absl::StatusOr<TimeTravelMessage> ReceiveTimeTravel();

  // Handles one pending device message if either channel has one; false if
  // neither does.
  absl::StatusOr<bool> ServeDevice(bool main_ready, bool backend_ready);

  std::unique_ptr<UnixTimeTravelLink> time_travel_;
  UnixVhostUserLink *vhost_user_;
  VhostUserBlk *device_ = nullptr;
  bool main_closed_ = false;
  bool backend_closed_ = false;
};

}  // namespace dcfs

#endif  // TEST_QEMU_COMBINED_LINK_H_
