// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What an NFS server says to a client machine that has booted anew: the first
// two calls of a mount by NFSv4.2, sent by the test itself, since a guest has
// one kernel and cannot boot its client alone.
#ifndef DCFS_TEST_QEMU_GUEST_NFS_BOOTED_CLIENT_H_
#define DCFS_TEST_QEMU_GUEST_NFS_BOOTED_CLIENT_H_

#include <cstdint>

#include "absl/status/statusor.h"

namespace dcfs {

// RFC 8881 section 15.1: the server cannot do it yet, and the client asks
// again.
inline constexpr uint32_t kNfs4ErrDelay = 10008;

// The answer of the server on 127.0.0.1 (nfsstat4, 0 is NFS4_OK) to the
// CREATE_SESSION, after an EXCHANGE_ID, of a client with the name that this
// machine's own gives itself (fs/nfs/nfs4proc.c:
// nfs4_init_uniform_client_string, Linux v6.18) and the verifier of another
// boot. NFS4_OK means that the server has put it in the place of this
// machine's client, which will have to begin anew.
absl::StatusOr<uint32_t> CreateSessionAfterABoot();

}  // namespace dcfs

#endif  // DCFS_TEST_QEMU_GUEST_NFS_BOOTED_CLIENT_H_
