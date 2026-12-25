// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_NFS_SERVER_H_
#define TEST_QEMU_GUEST_NFS_SERVER_H_

// The commands that start a loopback NFS server of one version in a guest's
// Debian root and mount it: apart from the test that runs them
// (guest/cthon04_test.cc), so nfs_server_test.cc can check
// them without a server.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// What the server serves: kV3AndV4 both at once, for a test that mounts both
// (the first NfsMountArgs overload takes kV3 and kV4 only).
enum class NfsVersion { kV3, kV4, kV3AndV4 };

// nfsd's lease time unless a test asks for another, in seconds. nfsd takes
// 10 to 3600 (fs/nfsd/nfsctl.c:write_leasetime, Linux v6.18.0).
inline constexpr int kDefaultLeaseSeconds = 30;

// Starts nfsd: runs `command` (the program that reaches rpc.nfsd and its
// arguments before rpc.nfsd's own; a path, not searched for) followed by
// rpc.nfsd's arguments, and returns what it printed. Those are grace 10 s,
// lease `lease_seconds`, only `version` on, and 8 threads. The times and the
// thread count are guest/nfs.sh's (NFSD_TIMES and the 8 after it): the 90 s
// defaults of grace and lease made the first OPEN of a run wait the whole grace
// period. The other version is turned off by name, since nfsd serves NFSv3
// whenever it is built (fs/nfsd/Kconfig, Linux v6.18.0: "Support for NFS
// version 3 (RFC 1813) is always available when CONFIG_NFSD is selected"). An
// error Status if the command does not exit 0, with what it printed.
absl::StatusOr<std::string> StartNfsd(std::vector<std::string> command,
                                      NfsVersion version,
                                      int lease_seconds = kDefaultLeaseSeconds);

// rpc.mountd's arguments after argv[0]: the version flags rpc.nfsd gets and
// --foreground (no daemonization).
std::vector<std::string> RpcMountdArgs(NfsVersion version);

// mount(8)'s arguments after argv[0] that mount `source` (host:path) at
// `target` with `version`, locking on (no nolock). NFSv4 is minor version
// 4.0, not 4.1 or 4.2. 4.0 has no sessions,
// so nfsd tries a blocking lock rather than queueing it
// (fs/nfsd/nfs4state.c:nfsd4_lock) and the client retries a denied one itself
// (fs/nfs/nfs4proc.c:nfs4_retry_setlk_simple, Linux v6.18.0).
std::vector<std::string> NfsMountArgs(NfsVersion version,
                                      std::string_view source,
                                      std::string_view target);

// The protocol version of an NFS client mount: the server serves all of
// NFSv4's minor versions at once (`NfsVersion::kV4`), a mount asks for one.
enum class NfsClientVersion { kV3, kV40, kV41, kV42 };

// mount(8)'s arguments after argv[0] that mount `source` at `target` with
// `version` and then `extra_options` (a comma-separated list, or none). The
// overload above can ask for NFSv4.0 only.
std::vector<std::string> NfsMountArgs(NfsClientVersion version,
                                      std::string_view source,
                                      std::string_view target,
                                      std::string_view extra_options = "");

// How often this machine's NFS client has called `op` ("LOOKUP"), over all its
// mounts (/proc/self/mountstats).
absl::StatusOr<int64_t> NfsClientCalls(std::string_view op);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_NFS_SERVER_H_
