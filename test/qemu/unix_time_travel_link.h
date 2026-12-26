// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The controller's real link to a UML guest: a connected Unix stream socket
// carrying struct um_timetravel_msg (include/uapi/linux/um_timetravel.h,
// Linux v6.18.0), 16 bytes each way (row F1540, step 7a).
#ifndef TEST_QEMU_UNIX_TIME_TRAVEL_LINK_H_
#define TEST_QEMU_UNIX_TIME_TRAVEL_LINK_H_

#include <cstddef>
#include <memory>
#include <span>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "test/qemu/time_travel_controller.h"

namespace dcfs {

class UnixTimeTravelLink : public TimeTravelLink {
 public:
  // InvalidArgument for a descriptor that is not open.
  static absl::StatusOr<std::unique_ptr<UnixTimeTravelLink>> Create(
      FileDescriptor socket);

  // The socket, for a caller that polls it with others (CombinedLink).
  const FileDescriptor &connection() const { return socket_; }

  // Blocks on the socket. OutOfRange once the guest has closed it between
  // messages, DataLoss if it closed inside one.
  absl::StatusOr<TimeTravelMessage> Receive() override;
  absl::Status Send(const TimeTravelMessage &message) override;
  // The ACK with a new memfd that holds `shared_page` and a descriptor of
  // /dev/null as the log fd, in the order of enum
  // um_timetravel_shared_mem_fds.
  absl::Status SendStartAck(const TimeTravelMessage &ack,
                            std::span<const std::byte> shared_page) override;

 private:
  explicit UnixTimeTravelLink(FileDescriptor socket);

  FileDescriptor socket_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_UNIX_TIME_TRAVEL_LINK_H_
