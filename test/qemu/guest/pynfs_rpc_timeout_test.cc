// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The pynfs NFSv4 clients wait for a reply as long as it takes.
//
// pynfs-0.5's RPCClient (nfs4.0/lib/rpc/rpc.py) gives every socket a 15
// second timeout, and a reply after it fails the test with "TimeoutError:
// timed out". Whether a server answers within 15 seconds is a time bound,
// and under load it failed the differential's verdict on the plain nfsd (one
// run in thirteen, 2026-12-13) and could as well on dcfs's. The differential
// must not rest on it: a reply is an event, and the hang guard is the Bazel
// test timeout. This test runs the client as the image carries it (the patched
// overlay), connects it to a socket that has not answered, and asks the sockets
// the client waits on (the one it connects and the one it reconnects) for their
// timeout.

#include <string>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/pynfs_rpc_timeout_probes.h"

namespace {

using ::absl_testing::IsOk;
using ::dcfs::kClient41;
using ::dcfs::kProbe41Preamble;
using ::dcfs::kRpc40;
using ::dcfs::kRpc41;
using ::dcfs::PynfsRunPython;

// Run by the image's python3, chrooted in it: argv[1] is the shipped rpc.py.
// The XDR modules xdrgen writes in the guest (rpc_const, rpc_type, rpc_pack)
// are replaced by stand-ins, which is all constructing a client needs.
constexpr char kProbe[] = R"py(
import os, socket, sys, types
rpc_py = sys.argv[1]
sys.path.insert(0, os.path.dirname(os.path.dirname(rpc_py)))
const = types.ModuleType('rpc.rpc_const')
const.AUTH_NONE = 0
const.AUTH_SYS = 1
const.os = os  # rpc.py reaches os through the star import
kinds = types.ModuleType('rpc.rpc_type')
kinds.opaque_auth = lambda *fields: fields
pack = types.ModuleType('rpc.rpc_pack')
pack.RPCPacker = object
pack.RPCUnpacker = lambda data: object()
for module in (const, kinds, pack):
    sys.modules[module.__name__] = module
import rpc.rpc
listener = socket.socket()
listener.bind(('127.0.0.1', 0))
listener.listen(2)
client = rpc.rpc.RPCClient('127.0.0.1', listener.getsockname()[1])
for name, sock in (('connected', client.socket),
                   ('reconnected', client.reconnect())):
    print('%s socket timeout: %s' % (name, sock.gettimeout()))
    if sock.gettimeout() is not None:
        sys.exit(1)
)py";

// What the selected tests reach of the close: the waits and the closes.
constexpr char kProbe41Close[] = R"py(
ours, theirs = socket.socketpair()
ours.setblocking(0)
alarm = Alarm()
pipe = r.RpcPipe(ours, alarm)
call = r.DeferredData()
pipe._pending[7] = call
handler = r.ConnectionHandler.__new__(r.ConnectionHandler)
handler.readlist, handler.writelist, handler.errlist = set(), set(), set()
fd = ours.fileno()
handler.sockets = {fd: pipe}
theirs.close()
# What the polling loop does when the server closes the connection.
if pipe.recv_records(4096) is not None:
    fail('the closed connection did not read as closed')
handler._event_close(fd)
# The close fills the call on a thread of its own: wait for it as the caller
# does, with no timeout.
try:
    call.wait()
except r.RPCTimeout:
    fail('the call in flight timed out: the close did not tell it')
except r.RPCError as e:
    print('the call in flight was told: %s' % e)
else:
    fail('the call in flight was told of no error')

try:
    pipe.rpc_send(None)
except r.RPCError as e:
    print('a send on the closed pipe raised: %s' % e)
else:
    fail('a send on the closed pipe did not raise')
if alarm.buzzed:
    fail('a send on the closed pipe woke the polling thread')

# A server that sends a reply and then closes: the reply is handled on its
# record's thread, which is held here until the close has been seen, and the
# call must get the reply, not the error of the close.
ours, theirs = socket.socketpair()
ours.setblocking(0)
pipe = r.RpcPipe(ours, Alarm())
call = r.DeferredData()
pipe._pending[9] = call
handler = r.ConnectionHandler.__new__(r.ConnectionHandler)
handler.readlist, handler.writelist, handler.errlist = set(), set(), set()
fd = ours.fileno()
handler.sockets = {fd: pipe}
release = threading.Event()

def handle_record(record, from_pipe):
    release.wait()
    call.fill(('reply', record))

handler._event_rpc_record = handle_record
theirs.send(frame(struct.pack('>LL', 0x101, r.REPLY) + b'body'))
theirs.close()
handler._event_read(pipe.recv_records(4096), fd)
if pipe.recv_records(4096) is not None:
    fail('the closed connection did not read as closed')
handler._event_close(fd)
if call._filled.is_set():
    fail('the close told the call before its reply was handled')
release.set()
try:
    call.wait()
except r.RPCError as e:
    fail('a call whose reply arrived before the close was told: %s' % e)
else:
    print('the reply read before the close reached the call: %s' % (call.data,))

# A record queued on a pipe the polling thread then closes: waking the
# polling thread for it must not put the dead descriptor on its write list.
ours, theirs = socket.socketpair()
alarm = Alarm()
pipe = r.RpcPipe(ours, alarm)
handler = r.ConnectionHandler.__new__(r.ConnectionHandler)
handler.readlist, handler.writelist, handler.errlist = set(), set(), set()
fd = ours.fileno()
handler.sockets = {fd: pipe}
handler.wsize = 4098
pipe.push_record(b'queued while the pipe was open')
handler._event_close(fd)
handler._buzz_write_ready(pipe)
if handler.writelist:
    fail('a record queued before the close put %s on the write list'
         % handler.writelist)
else:
    print('nothing was put on the write list for the closed pipe')

# The threads of finished reply records are not kept for the life of the pipe.
ours, theirs = socket.socketpair()
ours.setblocking(0)
pipe = r.RpcPipe(ours, Alarm())
handler = r.ConnectionHandler.__new__(r.ConnectionHandler)
handler._event_rpc_record = lambda record, from_pipe: None
handler.sockets = {ours.fileno(): pipe}
for xid in (21, 22, 23):
    if xid > 21:
        pipe._record_threads[-1].join()
    theirs.send(frame(struct.pack('>LL', xid, r.REPLY) + b'body'))
    handler._event_read(pipe.recv_records(4096), ours.fileno())
if len(pipe._record_threads) != 1:
    fail('%d reply threads are kept for a pipe whose earlier ones ended'
         % len(pipe._record_threads))
else:
    print('only the unfinished reply thread is kept')
sys.exit(1 if failures else 0)
)py";

// The 4.1 client's NFS4Client (nfs4.1/nfs4client.py), whose listen every
// COMPOUND waits through. The module needs the generated nfs4 modules to
// import, so the two methods are taken out of its syntax tree and run with a
// stand-in pipe that records the timeout it is given: listen's default, and
// compound, which must pass none.
constexpr char kProbeClient[] = R"py(
import ast, sys
path = sys.argv[1]
tree = ast.parse(open(path).read(), path)
client_class = [n for n in tree.body
                if isinstance(n, ast.ClassDef) and n.name == 'NFS4Client'][0]
methods = {n.name: n for n in client_class.body
           if isinstance(n, ast.FunctionDef)}
namespace = {'SHOW_TRAFFIC': 0}
exec(compile(ast.Module(body=[methods['listen'], methods['compound']],
                        type_ignores=[]), path, 'exec'), namespace)
waited = []

class Pipe(object):
    def listen(self, xid, timeout):
        waited.append(timeout)
        return None, None

class Client(object):
    c1 = Pipe()
    summary = None
    listen = namespace['listen']
    compound = namespace['compound']
    def create_tag(self):
        return b''
    def compound_async(self, *args, **kwargs):
        return 1

client = Client()
client.listen(1)
client.compound([])
print('NFS4Client waited with timeouts: %s' % waited)
if waited != [None, None]:
    sys.exit(1)
)py";

TEST(PynfsRpcTimeout, The41ClientWaitsAndIsToldWhenTheConnectionCloses) {
  EXPECT_THAT(
      PynfsRunPython(std::string(kProbe41Preamble) + kProbe41Close, kRpc41),
      IsOk());
}

struct TimeoutProbe {
  std::string_view name;
  std::string_view probe;
  std::string_view client;
};

class PynfsRpcTimeoutTest : public testing::TestWithParam<TimeoutProbe> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(PynfsRpcTimeoutTest, IsNotSet) {
  EXPECT_THAT(PynfsRunPython(GetParam().probe, GetParam().client), IsOk());
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, PynfsRpcTimeoutTest,
    testing::Values(
        TimeoutProbe{"EveryCompoundOfThe41ClientWaitsWithoutATimeout",
                     kProbeClient, kClient41},
        TimeoutProbe{"TheSocketsAClientWaitsOnHaveNoTimeout", kProbe, kRpc40}),
    bedrock::CaseName());

}  // namespace
