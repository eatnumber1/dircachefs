// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The patched pynfs 4.1 client's close, with a CALL being handled. It is a
// test of its own because, on a client that waits for the CALL, it does not
// end and the Bazel limit ends it: in another target that would hide the
// results of the other probes under one timeout.

#include <string>

#include "absl/status/status_matchers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/pynfs_rpc_timeout_probes.h"

namespace {

using ::absl_testing::IsOk;
using ::dcfs::kProbe41Preamble;
using ::dcfs::kRpc41;
using ::dcfs::PynfsRunPython;

// A CALL record (a backchannel call) is handled on a thread that may wait,
// with no timeout, for the reply to a call of its own on the same pipe, and
// that reply can only come from the close: the close must not wait for the
// threads of CALL records, or both wait for each other. On the base tree the
// check of the wait's default fails it at once; where the close joins every
// thread it does not end, and the Bazel limit ends it.
constexpr char kProbe41CallThread[] = R"py(
ours, theirs = socket.socketpair()
ours.setblocking(0)
pipe = r.RpcPipe(ours, Alarm())
call = r.DeferredData()
pipe._pending[11] = call
handler = r.ConnectionHandler.__new__(r.ConnectionHandler)
handler.readlist, handler.writelist, handler.errlist = set(), set(), set()
fd = ours.fileno()
handler.sockets = {fd: pipe}

def handle_call(record, from_pipe):
    try:
        call.wait()
    except r.RPCTimeout:
        fail('the call timed out: the close did not tell it')
    except r.RPCError:
        pass

handler._event_rpc_record = handle_call
theirs.send(frame(struct.pack('>LL', 5, r.CALL) + b'body'))
theirs.close()
handler._event_read(pipe.recv_records(4096), fd)
if pipe.recv_records(4096) is not None:
    fail('the closed connection did not read as closed')
handler._event_close(fd)
try:
    call.wait()
except r.RPCTimeout:
    fail('the call timed out: the close did not tell it')
except r.RPCError as e:
    print('a call was told of the close while a CALL record was handled: %s'
          % e)
else:
    fail('the call was told of no error')
sys.exit(1 if failures else 0)
)py";

TEST(PynfsRpcTimeout, The41CloseIsNotHeldUpByTheThreadOfACall) {
  EXPECT_THAT(PynfsRunPython(std::string(kProbe41Preamble) + kProbe41CallThread,
                             kRpc41),
              IsOk());
}

}  // namespace
