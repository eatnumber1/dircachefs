// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the probes of the patched pynfs clients share: the stand-ins and
// helpers the 4.1 scripts begin with, and the running of a script by the
// python3 of the Debian image that carries the patched tree at /opt/pynfs.
// The tests run in a guest (qemu_cc_test with that image as its rootfs): the
// image is mounted and the script run chrooted in it, as cthon04_test.h does.
#ifndef TEST_QEMU_GUEST_PYNFS_RPC_TIMEOUT_PROBES_H_
#define TEST_QEMU_GUEST_PYNFS_RPC_TIMEOUT_PROBES_H_

#include <sys/mount.h>  // IWYU pragma: keep (MS_RDONLY)

#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/process.h"
#include "test/qemu/guest/guest.h"

namespace pynfs_probes {

// The 4.1 client's rpc/rpc.py (the package the nfs4.1 tests import as rpc).
// What the selected tests reach is probed:
//   - DeferredData.wait, whose default the connect() handshake waits with;
//   - a call in flight when the server closes the connection: without a
//     timeout nothing else ends its wait, so the close is the event that
//     fills it with an error (ConnectionHandler._event_close);
//   - a send on a pipe the polling thread has closed, which would put the
//     dead descriptor on its write list and make select fail: it raises to
//     its caller.
// make_call_function is not probed: only the RPCSEC_GSS environment calls it.
inline constexpr char kProbe41Preamble[] = R"py(
import os, socket, struct, sys, threading, types
rpc_py = sys.argv[1]
sys.path.insert(0, os.path.dirname(os.path.dirname(rpc_py)))
const = types.ModuleType('rpc.rpc_const')
const.CALL = 0
const.REPLY = 1
kinds = types.ModuleType('rpc.rpc_type')
pack = types.ModuleType('rpc.rpc_pack')
class Packer(object):
    # Enough for rpc_send to reach push_record, so that a send which is not
    # refused is seen to queue its record and wake the polling thread.
    def pack_rpc_msg(self, msg):
        pass
    def get_buffer(self):
        return b''

pack.RPCPacker = Packer
pack.RPCUnpacker = object
for module in (const, kinds, pack, types.ModuleType('rpc.security'),
               types.ModuleType('rpc.rpclib')):
    sys.modules[module.__name__] = module
import rpc.rpc as r

failures = []

def fail(why):
    print(why)
    failures.append(why)

def frame(payload):
    return struct.pack('>L', 0x80000000 | len(payload)) + payload

class Alarm(object):
    def __init__(self):
        self.buzzed = []
    def buzz(self, *args):
        self.buzzed.append(args)

# The wait every call ends with, when the caller names no timeout: the base
# tree passes 300, and then RPCTimeout, a kind of RPCError, would read as
# "told of the close". Checked first, so the base tree fails here at once.
waited = []

class Event(object):
    def wait(self, timeout):
        waited.append(timeout)
    def isSet(self):
        return True

deferred = r.DeferredData()
deferred._filled = Event()
deferred.wait()
if waited != [None]:
    fail('DeferredData.wait passed %s to its event' % waited)
    sys.exit(1)  # every later wait would take that long
)py";

// Where the Debian image is mounted, and the files of the patched tree in it.
inline constexpr char kDebian[] = "/debian";
inline constexpr char kRpc40[] = "/opt/pynfs/nfs4.0/lib/rpc/rpc.py";
inline constexpr char kRpc41[] = "/opt/pynfs/rpc/rpc.py";
inline constexpr char kClient41[] = "/opt/pynfs/nfs4.1/nfs4client.py";

inline absl::Status MountDebian() {
  ASSIGN_OR_RETURN(std::string cmdline,
                   dcfs::testonly::ReadFileToString("/proc/cmdline"));
  constexpr std::string_view kWord = "dcfs_rootfs=";
  std::optional<std::string> device;
  for (std::string_view word :
       absl::StrSplit(cmdline, absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    if (absl::StartsWith(word, kWord)) {
      device = std::string(word.substr(kWord.size()));
    }
  }
  if (!device) {
    return absl::FailedPreconditionError(
        "no dcfs_rootfs= on the kernel command line: the target has no "
        "rootfs");
  }
  // The 4.0 probe connects to a socket of its own on the loopback.
  RETURN_IF_ERROR(
      dcfs::testonly::RunCommand({"/bin/ip", "link", "set", "lo", "up"}));
  RETURN_IF_ERROR(dcfs::Mkdir(kDebian));
  return dcfs::backing::Mount(device->c_str(), kDebian, "ext4", MS_RDONLY,
                              nullptr);
}

// Mounts the image once for the test binary.
inline absl::Status PrepareDebian() {
  static const absl::Status kMounted = MountDebian();
  return kMounted;
}

// Runs `script` with python3 -I chrooted in the image, with `file` (a path
// in the image) as its argument.
inline absl::Status RunPython(std::string_view script, std::string_view file) {
  RETURN_IF_ERROR(PrepareDebian());
  return dcfs::testonly::RunCommand({"/bin/chroot", kDebian, "/usr/bin/python3",
                                     "-I", "-c", std::string(script),
                                     std::string(file)});
}

}  // namespace pynfs_probes

#endif  // TEST_QEMU_GUEST_PYNFS_RPC_TIMEOUT_PROBES_H_
