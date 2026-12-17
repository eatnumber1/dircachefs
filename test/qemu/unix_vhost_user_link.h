// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The device's real sockets for vhost-user (row F1540, step 7a): the main
// socket, and the backend-request channel the guest hands over with
// SET_SLAVE_REQ_FD. A message is struct vhost_user_header, packed to 12 bytes
// (request, flags, size; arch/um/drivers/vhost_user.h, Linux v6.18.0), then
// `size` bytes of payload; descriptors travel with the header (SCM_RIGHTS).
#ifndef TEST_QEMU_UNIX_VHOST_USER_LINK_H_
#define TEST_QEMU_UNIX_VHOST_USER_LINK_H_

#include <memory>
#include <optional>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/fd.h"
#include "test/qemu/vhost_user_blk.h"

namespace dcfs {

class UnixVhostUserLink : public VhostUserLink {
 public:
  // The largest payload a message may declare; a longer one is
  // InvalidArgument, not an allocation of whatever the peer says.
  static constexpr std::size_t kMaxPayloadBytes = 4096;
  // The most descriptors one message may carry (VHOST_MEMORY_MAX_NREGIONS).
  static constexpr std::size_t kMaxFds = 8;

  // InvalidArgument for a descriptor that is not open.
  static absl::StatusOr<std::unique_ptr<UnixVhostUserLink>> Create(
      FileDescriptor socket);

  const FileDescriptor &connection() const { return socket_; }
  // The backend-request channel; null until SET_SLAVE_REQ_FD has arrived.
  const FileDescriptor *backend() const {
    return backend_.has_value() ? &*backend_ : nullptr;
  }

  // Blocks for the next message on the main socket. Its `fds` are numbers of
  // descriptors this link owns until it is destroyed (the one of
  // SET_SLAVE_REQ_FD becomes backend()). OutOfRange once the guest has closed
  // the socket between messages, DataLoss if it closed inside one.
  absl::StatusOr<VhostUserMessage> ReceiveMessage();
  // The same on the backend-request channel (the guest's replies): no
  // descriptors; FailedPrecondition before the channel exists.
  absl::StatusOr<VhostUserMessage> ReceiveBackendMessage();

  // InvalidArgument for a message with descriptors: the device sends none.
  absl::Status Reply(const VhostUserMessage &message) override;
  // FailedPrecondition before the channel exists.
  absl::Status SendBackendRequest(const VhostUserMessage &message) override;

 private:
  explicit UnixVhostUserLink(FileDescriptor socket);

  FileDescriptor socket_;
  std::optional<FileDescriptor> backend_;
  // Every other descriptor received, which the device uses by number.
  std::vector<FileDescriptor> held_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_UNIX_VHOST_USER_LINK_H_
