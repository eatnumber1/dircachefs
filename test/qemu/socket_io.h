// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whole-buffer reads and writes on a stream socket, for the controller's
// links (row F1540, step 7a). A peer that closes is an error, never a wait
// for bytes that cannot come.
#ifndef TEST_QEMU_SOCKET_IO_H_
#define TEST_QEMU_SOCKET_IO_H_

#include <cstddef>
#include <span>

#include "absl/status/status.h"
#include "bedrock/fd.h"

namespace dcfs {

// Fills `buffer` from `socket`. OutOfRange if the peer had closed before the
// first byte (a clean end between messages); DataLoss if it closed after
// some of them. An empty `buffer` is OK without a read.
absl::Status ReadMessage(const FileDescriptor &socket,
                         std::span<std::byte> buffer);

// The same for the rest of a message that has begun: the end is always
// DataLoss.
absl::Status ReadRest(const FileDescriptor &socket,
                      std::span<std::byte> buffer);

// Writes all of `data`, never raising SIGPIPE: a closed peer is a status.
absl::Status WriteAll(const FileDescriptor &socket,
                      std::span<const std::byte> data);

}  // namespace dcfs

#endif  // TEST_QEMU_SOCKET_IO_H_
