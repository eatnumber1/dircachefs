# pynfs (pynfs-0.5), the NFSv4 server conformance suite

F1131 pins pynfs, the NFSv4 server conformance suite from
github.com/linux-nfs/pynfs, as a test-only dependency. The suite speaks the
protocol itself, with no kernel NFS client in between, so it tests knfsd
serving an export directly. This directory carries the pin's build files,
the C++ differential runner (`pynfs_runner.cc`) and its baseline
(baseline.txt); this file carries the pin, the licence reading, the
differential's rule and the map of the locking groups' test behaviour --
which test checks which behaviour, and what is not covered. NFSv3 and NLM
locking are not covered by pynfs at all (the last section says why).

## Pin

Tag pynfs-0.5, pinned in MODULE.bazel as an http_archive:

```starlark
http_archive(
    name = "pynfs",
    build_file = "//third_party/pynfs:BUILD.pynfs",
    integrity = "sha256-DjpKAhA5ou36tIxCqvjpc+MtoG9m9FCL+gi81Kjj8Lg=",
    patch_args = ["-p1"],
    patches = [
        "//third_party/pynfs:0001-no-rpc-timeout.patch",
        "//third_party/pynfs:0002-unique-owners.patch",
    ],
    strip_prefix = "pynfs-pynfs-0.5",
    url = "https://github.com/linux-nfs/pynfs/archive/refs/tags/pynfs-0.5.tar.gz",
)
```

A second patch, 0002-unique-owners.patch, names the 4.0 client's lock owners
and verifier by a count instead of by `time.time()`: two lock owners made
back to back got one name when the virtual clock had not moved, and knfsd
answered NFS4ERR_BAD_SEQID (LOCK14, LOCK16; F1638).

The first patch, 0001-no-rpc-timeout.patch, takes the clients' timeouts off: the
NFSv4.0 client's 15 second socket timeout (RPCClient's `timeout` default,
nfs4.0/lib/rpc/rpc.py; the suite's NFS4Client passes none) and the 4.1
client's two 300 second bounds that the selected tests reach
(NFS4Client.listen in nfs4.1/nfs4client.py, which every COMPOUND waits
through, and DeferredData.wait in rpc/rpc.py, which connect() waits with).
With it a reply is an event: a server that answers late no longer fails a
test with "TimeoutError: timed out" or RPCTimeout, on either export, and a
server that never answers ends at the Bazel test timeout of the shard
(//test/qemu:pynfs_N_test: its class in test/qemu/guest_limits.bzl). The runner runs testserver.py --verbose and python -u, so the
log then names the code that was started last.

Without a timeout the close of a 4.1 connection is what ends the waits of the
calls in flight on it (ConnectionHandler._event_close, on a thread of its own
that first joins the threads handling the replies already read, not those of
CALLs, which may wait for a reply of their own, fills the unanswered ones
with an RPCError; 4.0's read raises on the closed socket and
its listen reconnects). A send on a closed pipe raises to its caller, and the
polling thread does not put the descriptor of a pipe it closed on its write
list (it used to, and select failed and ended the thread). The bounds
the selected tests do not reach are left alone: make_call_function (only the
RPCSEC_GSS environment calls it), NFS4Client.control's 30 s (no test calls
it) and the 10 s and 5 s of the server stubs.
//test/qemu:pynfs_rpc_timeout_test asks the patched clients, with the image's
python3 chrooted in it in a guest (the image is //third_party/debian:
rootfs_pynfs, which carries the patched tree): the 4.0 sockets' timeout; what
the 4.1 handshake wait receives; what a call in flight is told when the
connection closes, and a send on the closed pipe; and the timeout
NFS4Client.listen and compound pass (NFS4Client is taken out of
nfs4client.py's syntax tree, which needs the generated nfs4 modules to
import). //test/qemu:pynfs_rpc_timeout_call_thread_test, a target of its own
because it does not end where the close waits for a CALL, probes that the
close does not wait for the thread of a backchannel CALL.

The archive's sha256 is
0e3a4a021039a2edfab48c42aaf8e973e32da06f66f4508bfa08bcd4a8e3f0b8 (the
base64 form is the integrity string).

Why this tag: pynfs-0.5 (2026-03-27) is the newest tag of
github.com/linux-nfs/pynfs. That GitHub repository is pynfs's canonical
upstream now, not the older git.linux-nfs.org one. Its CONTRIBUTING file
(Chuck Lever, 2026-11-20) says "Clone the latest source code from
https://github.com/linux-nfs/pynfs.git. The repository at git.linux-nfs.org
is no longer updated." The old repository's master,
git.linux-nfs.org/projects/bfields/pynfs.git at d09d098c (2022-10-28), is an
ancestor of GitHub's master at e315fb80 (2026-11-20), which has 38 more
commits, and the tag pynfs-0.5 is not in the old repository. (Checked
2026-12-03 with `git ls-remote` and a scratch fetch of both.)

## Updating the pin

1. Pick a newer tag (`git ls-remote --tags
   https://github.com/linux-nfs/pynfs`) and set `url` and `strip_prefix` in
   `MODULE.bazel`, and the comment above the `http_archive` there.
2. Download the archive, hash it (`sha256sum`, then base64 for `integrity`)
   and set `integrity`.
3. In this file's "Pin" section and its title, set the tag, the
   URL, both forms of the hash and why the tag (its date, and that it is
   still the newest).
4. Re-read the licence: the new tree's COPYING and README against the
   "Licence" section (still GPL-2.0 with no "or later", PLY still not in
   the tarball, the README's caveats still the ones the differential
   implements), and update that section and `tools/licenses.json` if it
   changed. Set the tag in the pynfs row of
   `docs/rules/licenses/_sections.md` (its version column) and run
   `bazel run //tools:rules_gen -- --write`, which writes
   `docs/licenses.md`.
5. Run the pure parser tests (`//third_party/pynfs:pynfs_parser_test`),
   the guest file-reader tests (`//third_party/pynfs:pynfs_file_test`) and
   the suite with its differential (`//test/qemu:pynfs_test`). New, renamed or
   removed codes change what runs: update `locking_tests.txt` (the runner's
   default request), `PYNFS_SHARDS` in test/qemu/BUILD.bazel (which guest
   runs the code; `//test/qemu:pynfs_shards_test` fails on a code in none
   or in two), and `baseline.txt` for each failure that is knfsd's,
   the kernel's or the suite's own and the same on both exports (its why
   says so), deleting the entries that no longer fail; run again.
6. Re-read `serverhelper()` in both `environment.py` files (the runner's
   `--serverhelperarg` word, cited in `third_party/pynfs/pynfs_tests.h`
   with the tag), and update that citation. Re-read the locking groups'
   tests in the new tree and update "The map"
   (each test's function, what it asserts and what is not covered), and
   "What pynfs does not cover" if the suite now covers more.
7. Update the version in `tools/sbom/pins.json` only if its extraction rule
   needs it (it reads `strip_prefix`; `pynfs-pynfs-0.5` gives 0.5, and a
   tag of the same shape needs no change).

## The guest image

//third_party/debian:rootfs_pynfs is the Debian rootfs with the whole
@pynfs tree (BUILD.pynfs's :all), the runner, baseline.txt and the test
list (locking_tests.txt, the runner's default request) laid under
/opt/pynfs; //test/qemu:pynfs_test's guests boot it with the thin guest script
test/qemu/guest/pynfs.sh. python3 and python3-ply are in MODULE.bazel's
apt.install: the interpreter and the parser generator the runner runs the
suite's generation with. The runner takes codes and flags as arguments
(see "The differential"), so another target can name its own list against
the same binary.

Nothing is compiled from the pinned tree. It ships no generated files: its
xdr/xdrgen.py turns every .x file into <base>_const.py, <base>_type.py and
<base>_pack.py beside it (xdr/README.md), and the suite imports them at
runtime. The runner runs that generation in the guest, once, before the
first test, with the guest's python3 and PLY from the distribution's
python3-ply package, over every .x file of the directories the two server
suites import from (nfs4.0/xdrdef, nfs4.0/lib/rpc, nfs4.0/lib/rpc/rpcsec,
nfs4.1/xdrdef and the top-level rpc/ that nfs4.1's use_local.py adds to
sys.path) -- the same set the suites' own setup.py generate steps cover.

## Licence

pynfs is GPL-2.0, with no "or later" (COPYING: "This project as a whole is
available under the terms of version 2 of the GNU General Public License as
published by the Free Software Foundation"). It is test-only: the suite runs
in the guests against knfsd, and nothing of it is linked into a dcfs binary,
per docs/rules/licenses/gpl-no-linking.md -- the same reading as xfstests,
gawk and the libfuse tests, which tools/licenses.json declares the same way
(@@+http_archive+pynfs is GPL-2.0 in the decl).

The same COPYING names the bundled PLY as LGPL-2.1-or-later and the .x files
a simplified BSD licence (the IETF Trust's). PLY is not in the tarball:
xdr/xdrgen.py imports it, and nothing of it is fetched by this pin -- the
runner takes it from the distribution's python3-ply package in the guest,
which states BSD-3-clause (the pinned .deb's copyright file, read:
docs/licenses.md's Debian table).

pynfs's own README carries two caveats the differential implements: the server
under test must permit connections from high port numbers (the export options
therefore carry insecure), and test results should "not be considered
authoritative statements about the protocol" -- the basis for baseline.txt,
which records the failures that are knfsd's, the kernel's or the suite's own,
not dcfs's.

## The differential

The rule the comparison implements: dcfs sets no FUSE_POSIX_LOCKS and no
FUSE_FLOCK_LOCKS, so the kernel keeps file locks locally within the dcfs
mount (Linux v6.18.65, fs/fuse/file.c:fuse_file_lock / :fuse_file_flock).
With no_lock, fuse_file_lock uses posix_test_lock for F_GETLK and
posix_lock_file for setting locks; with no_flock, fuse_file_flock uses
locks_lock_file_wait. These paths do not send FUSE lock requests. Thus
knfsd's locks on the dcfs export are those kernel-local locks -- the
same mechanism, on the same kernel, that the plain export exercises. A pynfs
outcome is therefore expected to be identical on both exports.

The runner is four guests, //test/qemu:pynfs_0_test_uml to pynfs_3_test_uml
(UML with time-travel=ext, no QEMU run), and
//test/qemu:pynfs_test is the suite of them: PYNFS_SHARDS in
test/qemu/BUILD.bazel gives each its test codes (the `dcfs_pynfs_codes=`
kernel word), and //test/qemu:pynfs_shards_test holds that every code of
locking_tests.txt is in exactly one of them and every baseline entry is of
a listed code. Each guest boots the pynfs image with a
16 MiB raw spare disk at /dev/vda, a 256 MiB ext4 disk at /dev/vdb (the
one backing) and the nfsd and nfsv4 modules, and runs the differential over its codes. It mounts the backing
at /src and starts
knfsd with --grace-time 90 --lease-time 90
--no-nfs-version 3 --nfs-version 4 (guest/nfs.sh's values, the kernel's
defaults: fs/nfsd/nfs4state.c nfsd4_init_leases_net, Linux v6.18; the guest's
clock is virtual, so they cost no wall time) and rpc.nfsd's default eight
threads. Phase A
exports the plain backing (/src) as the v4 pseudo-root (rw,
no_subtree_check, no_root_squash, insecure -- insecure
because pynfs's own README requires the server to accept connections from
high port numbers) and runs the requested codes and flags through pynfs's
own testserver.py; phase B unexports it, only then starts mount.dcfs of
/src at /mnt (phase A writes the backing directly, which dcfs, assuming it is
the only writer, must not be mounted on), exports the dcfs mount (/mnt) with
the same options and the same nfsd, and runs the same request. Phase B starts
from the tree phase A left, not from an empty backing: pynfs's --maketree
recreates /tree's objects and its init empties the test directory
(nfs4.0/servertests/environment.py, `_maketree` and `init`; nfs4.1's
likewise), so each run sees the same starting state of pynfs's own making.
Then every
test code's outcome is compared between the two exports.

What is requested: the runner's arguments are pynfs codes and flags, passed
verbatim to both runs (each name goes to the suite that knows it; one
neither knows is an error before any run). With no arguments it reads
third_party/pynfs/locking_tests.txt (in the guest
/opt/pynfs/locking_tests.txt): one pynfs code per line, each followed by a
`# why it is there` line, blank
and `#` lines skipped. A list that cannot be read, or that names no code, is
an error before any run: the runner prints the file and the read error and
rejects the list rather than running a partial request. That file names
every code of the map's group tables below, reclaim and reboot
included; the reboot codes drive pynfs's st_reboot.py, which asks its
--serverhelper to bounce knfsd. A kernel-command-line word
`dcfs_pynfs_codes=<comma-separated>` asks for a subset the same way
(qemu_test's cmdline= carries it) and overrides the list. The word
`dcfs_pynfs_daemon=<program>` names the program of another file system in the
image to run in place of dcfs, as `<program> /src /mnt`. Both runs pass
--maketree (the tree of special object types the LOCKT-on-special-file
tests need, and the /tmp directory the suite runs in) and --rundeps (the
locking tests depend on st_open.testOpen, CODE: MKFILE, which the list
does not name). The reboot codes in the list run the reboot group too:
pynfs's st_reboot.py asks its --serverhelper to do it, and the runner is
its own serverhelper (pynfs runs it as `runner --serverhelper-request
reboot`; the word keeps a lone `reboot` argument the pynfs test flag),
bouncing knfsd
the way guest/nfs.sh's nfs-db-wipe check does -- rpc.nfsd 0, then the
restart with the same args. No guest reboot happens, and nothing expires a
client here;
pynfs's courtesy tests, which this map does not list, are the ones that
would. Both st_reboot.py files note the reboot tests are not part of the
standard test suite.

One wait sits between starting knfsd and the first phase: nfsd answers
every state-changing operation NFS4ERR_GRACE for its grace period, and
pynfs's client does not retry through it the way the kernel's does
(guest/nfs.sh: the first open of the run, and the first after the bounce,
each wait out the grace period). The runner loopback-mounts the export once
and creates and removes a directory through it. The remove is the wait:
nfsd4_remove returns nfserr_grace while opens_in_grace (fs/nfsd/nfs4proc.c,
Linux v6.18), and the kernel client retries it until the server leaves
grace; the mount and nfsd4_create have no grace check. The remove is the
last step, and a failure of any step is an error, so the runner returns only
after grace has ended, and there is no timer of the runner's own.

The reboot tests wait the same way after a reboot. pynfs's own wait is a
sleep of the lease plus 5 s (st_reboot.py, `_waitForReboot`), which it takes
for the end of the grace period; with knfsd's grace and lease both 90 s that
guess is short, because grace ends when the server's timer for it runs, not
at the grace time. A probe on the guest's virtual clock saw the server's
v4_end_grace turn Y 91.0 to 93.3 s after the restart returned, and in the
run where the tests slept 95 s the next OPEN was still NFS4ERR_GRACE. So
third_party/pynfs/0001-no-rpc-timeout.patch has each reboot wait that ends
the grace period ask the serverhelper for "wait-grace-end" after its sleep,
and the runner answers it with the same probe mount, create and remove. The
waits that must stay inside grace (REBT3's and REBT11's halfway sleeps) and
testEdge1's lease-expiry sleep are as pynfs has them. In the 4.0 file the
changed waits are those of REBT1, REBT2, REBT3, REBT5, REBT6 (two), REBT8,
REBT10 and REBT11 (every `env.sleep(..., "Waiting for grace period to end")`);
REBT7 (testRootSquash) polls with 1 s sleeps until a create is not
NFS4ERR_GRACE and is left as it is. In the 4.1 file only REBT1's is changed:
the other REBT codes there are not run.

The verdicts come from pynfs's own results file (--outfile, a pickle of its
Test objects, read back with its own testmod; the XML file beside it carries
the same outcomes for a human reading the log). The outcome classes are
pynfs's own (testmod's): PASS, WARNING, OMIT, FAILURE and UNSUPPORTED (an
OMIT is a requested test whose dependency failed). A results line with any
other word, or in any other shape, fails the suite's run on that export,
and a baseline.txt line naming another class or a suite other than 40 or
41 fails the runner before any run. The comparison prints one TEST line
per (suite, code): PASS and WARNING print PASS (and the summary
counts them together as "PASS or WARNING"), an OMIT prints SKIP, a FAILURE
or UNSUPPORTED that is identical on both exports fails unless baseline.txt
records it (EXPECTED-FAIL: it is knfsd's, the kernel's or the suite's, not
dcfs's), and a divergence between the exports fails unless baseline.txt
records the accepted difference (EXPECTED-DIVERGENCE). A line of
baseline.txt also carries a message the runner must find in the failing
outcome of both exports, so a code that fails some other way than the line
says fails the target; its comment gives the format.

baseline.txt holds four entries, each an outcome pair identical on both
exports:

- LOCK18, LOCK19, LOCK21 and LOCK22 (nfs4.0) currently test nothing: each
  ends on pynfs's own str+bytes TypeError ("can only concatenate str (not
  "bytes") to str"), in the suite's code and not in dcfs's, before it
  asserts anything of the server. They are lost coverage, not equal
  behaviour: the runner counts them apart in its summary ("ran on nothing"),
  not as expected, and the follow-up row F1316 patches pynfs so they run and
  their lines go.

REBT11 (nfs4.0) was an entry while the runner started knfsd with grace 10 and
lease 30: its second OPEN, 17.5 s after the reboot, came after grace and was
OK. At the kernel's 90 s it is inside grace and the test passes, so its line
is gone.

The guest run of the list compares 83 codes: 79 PASS or WARNING, 0 expected,
4 that ran on nothing (LOCK18, LOCK19, LOCK21 and LOCK22) and 0
FAIL.

## The map

The map of what each test asserts, read from the pinned source; the second
column is the test function's name. The two suites' code spaces overlap
(REBT1 exists in both), so the runner and baseline.txt name every code with
its suite (40 = nfs4.0/servertests, 41 = nfs4.1/server41tests). A WARNING is
a tolerance: the test's check() accepts a second status through its warnlist
argument (nfs4.0/servertests/environment.py) and the test ends as a warning
instead of a failure, or the test calls pass_warn explicitly (LOCK4, and the
fair-queuing tests when a waiting owner's lock is stolen). An UNSUPPORTED is
a fail_support: the server refused the operation as unsupported, and the
suite accepts that.

Every code below is requested on both exports: phase A exports the plain
backing (/src), phase B the dcfs mount (/mnt), and the TEST lines compare
the two. The LOCK, LOCKT, LOCKU and RELEASE_LOCKOWNER
tables are nfs4.0/servertests (suite 40, so NFSv4.0 only); the reclaim and
reboot table names the suite per row (40 runs NFSv4.0, 41 NFSv4.1) because
REBT1 exists in both.

### LOCK (nfs4.0/servertests/st_lock.py)

| code | pynfs test | what it asserts |
|---|---|---|
| LOCK1 | testFile | a lock is taken on an open file and LOCKT sees it denied |
| LOCKHELD | testClose | closing a file with a lock releases the lock (or the server says LOCKS_HELD, UNSUPPORTED) |
| LOCK3 | testExistingFile | a file opened without create can be locked |
| LOCKRNG | test32bitRange | lock ranges beyond 32 bits (or the server says BAD_RANGE, UNSUPPORTED) |
| LOCKMRG | testOverlap | two overlapping LOCKs from one owner merge into one extent: lock offset 25 length 75, relock offset 50 length 75, and LOCKT reports offset 25, length 100 (LOCK_RANGE on the relock is UNSUPPORTED) |
| LOCKCHGD | testDowngrade | an atomic write-to-read downgrade in one LOCK: LOCKT then reports READ_LT (LOCK_NOTSUPP is UNSUPPORTED) |
| LOCKCHGU | testUpgrade | an atomic read-to-write upgrade in one LOCK: LOCKT then reports WRITE_LT (LOCK_NOTSUPP is UNSUPPORTED) |
| LOCK4 | testMode | a write lock on a file opened read-only: OK (WARNING, not POSIX-compliant) or OPENMODE |
| LOCK5 | testZeroLen | LOCK with length 0 is NFS4ERR_INVAL |
| LOCK6 | testLenTooLong | LOCK with offset + len overflowing u64 is NFS4ERR_INVAL |
| LOCK7 | testNoFh | LOCK with no current filehandle is NFS4ERR_NOFILEHANDLE |
| LOCK8a | testBadLockSeqid | LOCK with a wrong lockseqid is NFS4ERR_BAD_SEQID |
| LOCK8b | testBadOpenSeqid | LOCK with a wrong openseqid is NFS4ERR_BAD_SEQID |
| LOCK8c | testNonzeroLockSeqid | LOCK with a new lockowner and lockseqid 1 is NFS4ERR_BAD_SEQID (OK is WARNING) |
| LOCK9a | testOldLockStateid | LOCK with an outdated lock stateid is NFS4ERR_OLD_STATEID (BAD_STATEID is WARNING) |
| LOCK9b | testOldOpenStateid | LOCK with an outdated open stateid is NFS4ERR_OLD_STATEID (no tolerance) |
| LOCK9c | testOldOpenStateid2 | LOCK with an open stateid made old by a second open of the same owner (deny WRITE) is OLD_STATEID (BAD_STATEID is WARNING) |
| LOCK10 | testStaleClientid | LOCK with a bogus clientid is STALE_CLIENTID or BAD_STATEID |
| LOCK11 | testBadStateid | LOCK with the all-zero stateid is exactly BAD_STATEID |
| LOCK12a | testStaleLockStateid | LOCK with a stale lock stateid is STALE_STATEID (BAD_STATEID or OLD_STATEID is WARNING) |
| LOCK12b | testStaleOpenStateid | LOCK with a stale open stateid is STALE_STATEID (BAD_STATEID or OLD_STATEID is WARNING) |
| LOCK13 | testTimedoutGrabLock | a client's locks are released when its lease expires while another client renews: c1 locks, c2 renews 3 x (lease/2) while c1 expires, and c2's READ lock is then OK |
| LOCK14 | testGrabLock1 | a second open-owner is denied a read lock while a write lock stands, and gets it after the unlock |
| LOCK15 | testGrabLock2 | the same denial, across two client records |
| LOCK16 | testReadLocks1 | two open-owners hold read locks on the same file at once; after the first unlocks, its WRITE_LT relock is DENIED |
| LOCK17 | testReadLocks2 | two clients hold read locks on the same file at once; after the first unlocks, its WRITE_LT relock is DENIED |
| LOCK18 | testFairness | currently tests nothing (pynfs str+bytes TypeError, row F1316; baseline.txt), so what follows is what the test would assert: a blocking LOCK request queues, and a third owner cannot steal the lock the second waits for (a steal is WARNING, Locking is not fair; otherwise the waiting owner gets the lock) |
| LOCK19 | testBlockPoll | currently tests nothing (pynfs str+bytes TypeError, row F1316; baseline.txt), so what follows is what the test would assert: owner2's queued blocking lock is re-polled 4 times across renewals (each DENIED), and after the unlock the waiting owner gets the lock (a steal is WARNING) |
| LOCK20 | testBlockTimeout | a queued blocking lock is dropped when its owner never renews it: owner2 is queued (DENIED), the client renews for 3 x (lease/2) while owner2's request is left alone, owner1 unlocks, and owner3's lock is then OK |
| LOCK21 | testBlockingQueue | currently tests nothing (pynfs str+bytes TypeError, row F1316; baseline.txt), so what follows is what the test would assert: five owners queue for one lock and get it in turn (a steal by an out-of-turn owner is WARNING) |
| LOCK22 | testLongPoll | currently tests nothing (pynfs str+bytes TypeError, row F1316; baseline.txt), so what follows is what the test would assert: a queued blocking lock is not reaped while its owner renews in time: owner2 re-polls just in time after lease - 5 in a 2 x (lease - 5) window, and after the unlock the waiting owner gets the lock (a steal is WARNING) |
| LOCK23 | testOpenDowngradeLock | open R, open RW, LOCK, then OPEN_DOWNGRADE to R, which the test sends with the lock stateid; neither the LOCK nor the downgrade result is checked, so only the two opens are asserted |
| LOCK24 | testOpenUpgradeLock | open R, lock R, open W, unlock, downgrade to W, lock W, close: the READ and WRITE locks are checked to succeed; the unlock, downgrade and close results are not checked |

Not covered by the LOCK group:

- LOCK11g (testBadStateidganesha) and LOCK13a (testLockowner2) carry FLAGS:
  ganesha and are not in the list (they test ganesha-specific behaviour).
- The blocking-lock queue is exercised only with multiple owners of one
  client record (LOCK18, LOCK19, LOCK20, LOCK21 and LOCK22 all use env.c1
  with different lockowners); a queue across two client records is not
  tested. The denial itself is tested across two client records (LOCK15), and
  the lock-grab after a lease expiry is tested across two clients (LOCK13).
- In the LOCK, LOCKT and LOCKU files, the contents of a DENIED reply are
  read only by LOCKMRG (offset and length) and by LOCKCHGD and LOCKCHGU
  (lock type); none checks the conflicting owner.

### LOCKT (nfs4.0/servertests/st_lockt.py)

| code | pynfs test | what it asserts |
|---|---|---|
| LKT1 | testUnlockedFile | LOCKT on an unlocked file returns OK with no denied lock |
| LKT2a | testLink | LOCKT on a symlink is INVAL or SYMLINK |
| LKT2b | testBlock | LOCKT on a block device is INVAL |
| LKT2c | testChar | LOCKT on a character device is INVAL |
| LKT2d | testDir | LOCKT on a directory is ISDIR |
| LKT2f | testFifo | LOCKT on a FIFO is INVAL |
| LKT2s | testSocket | LOCKT on a socket is INVAL |
| LKT3 | testPartialLockedFile1 | LOCKT sees the unlocked part of a partially locked file as unlocked |
| LKT4 | testPartialLockedFile2 | LOCKT sees the locked part of a partially locked file as denied |
| LKT5 | test32bitRange | LOCKT ranges beyond 32 bits (or the server says BAD_RANGE, UNSUPPORTED) |
| LKTOVER | testOverlap | LOCKT with the lock's own owner reports no conflict: an exactly-matching own lock is OK, an overlapping own lock is OK or LOCK_RANGE (UNSUPPORTED) |
| LKT6 | testZeroLen | LOCKT with length 0 is INVAL |
| LKT7 | testLenTooLong | LOCKT with offset + len overflowing u64 is INVAL |
| LKT8 | testNoFh | LOCKT with no current filehandle is NOFILEHANDLE |
| LKT9 | testStaleClientid | LOCKT with a bogus clientid is exactly STALE_CLIENTID (no tolerance) |

Not covered by the LOCKT group:

- Every LOCKT test is sent from the connection that holds the lock (env.c1);
  a second client's LOCKT against a first client's lock is not tested.

### LOCKU (nfs4.0/servertests/st_locku.py)

| code | pynfs test | what it asserts |
|---|---|---|
| LKU1 | testFile | a held lock is released by LOCKU and LOCKT stops seeing it |
| LKUNONE | testUnlocked | LOCKU of a range no lock covers is OK (LOCK_RANGE is UNSUPPORTED) |
| LKUSPLIT | testSplit | LOCKU inside a locked range splits it (OK, or LOCK_RANGE is UNSUPPORTED) |
| LKUOVER | testOverlap | LOCKU overlapping a locked range is OK, because the server already accepts other non-matching LOCKUs (LOCK_RANGE here is a hard FAILURE, not a tolerance) |
| LKU2 | test32bitRange | after a whole-file LOCK, LOCKU of offset 0, length 0xffffffffffff is OK (BAD_RANGE or LOCK_RANGE is a hard FAILURE) |
| LKU3 | testZeroLen | LOCKU with length 0 is INVAL |
| LKU4 | testLenTooLong | LOCKU with offset + len overflowing u64 is INVAL |
| LKU5 | testNoFh | LOCKU with no current filehandle is NOFILEHANDLE |
| LKU6 | testBadLockSeqid | LOCKU with a wrong lockseqid is BAD_SEQID |
| LKU6b | testBadLockSeqid2 | LOCKU with lockseqid 0 after a relock is BAD_SEQID |
| LKU7 | testOldLockStateid | LOCKU with an outdated lock stateid is OLD_STATEID (BAD_STATEID is WARNING) |
| LKU8 | testBadLockStateid | LOCKU with the all-zero stateid is BAD_STATEID |
| LKU9 | testStaleLockStateid | LOCKU with a stale lock stateid is STALE_STATEID (BAD_STATEID or OLD_STATEID is WARNING) |
| LKU10 | testTimedoutUnlock | LOCKU after the lock's client lease expired is EXPIRED or OK: the test sleeps 1.5 x the lease, a conflicting second-client WRITE open forces the server to drop the state, and the LOCKU then answers |

Not covered by the LOCKU group:

- LKU6c (testBadLockSeqid3) carries FLAGS: ganesha and is not in the list.
- Every LOCKU test unlocks the same client record's own lock (env.c1); a
  LOCKU carrying another client's lock stateid is not tested.
- What stays locked after a partial LOCKU is never read back: LKUNONE,
  LKUSPLIT, LKUOVER and LKU2 check only the LOCKU status, with no LOCKT or
  conflicting LOCK after it.

### RELEASE_LOCKOWNER (nfs4.0/servertests/st_releaselockowner.py)

| code | pynfs test | what it asserts |
|---|---|---|
| RLOWN1 | testFile | a lockowner with no locks left is released |
| RLOWN2 | testFile2 | a lockowner is released after its file is removed |
| RLOWN3 | testLocksHeld | RELEASE_LOCKOWNER with a lock still held is LOCKS_HELD, and works after the unlock |

Not covered by the RELEASE_LOCKOWNER group:

- Each test exercises one file; a lockowner with locks on several files
  (release refused while any one stands, then succeeding after the last is
  dropped) is not tested.

### Reboot and reclaim

| code | suite | pynfs test | what it asserts |
|---|---|---|---|
| OPEN16 | 40 | testClaimPrev (st_open.py) | an OPEN with CLAIM_PREVIOUS outside the grace period is RECLAIM_BAD or NO_GRACE (the docstring assumes the test runs after grace) |
| RECC1 | 41 | testSupported (st_reclaim_complete.py) | RECLAIM_COMPLETE with rca_one_fs TRUE (after PUTROOTFH), then with FALSE, both OK |
| RECC2 | 41 | testReclaimAfterRECC | after RECLAIM_COMPLETE and a create, a CLAIM_PREVIOUS OPEN of that file is NO_GRACE. The test writes its warnlist as the bitwise OR `NFS4ERR_EXIST \| NFS4ERR_RECLAIM_BAD` (17 \| 10034 = 10035), so only RECLAIM_CONFLICT is WARNING; EXIST and RECLAIM_BAD FAILURE |
| RECC3 | 41 | testOpenBeforeRECC | a non-reclaim create before RECLAIM_COMPLETE is GRACE |
| RECC4 | 41 | testDoubleRECC | a second RECLAIM_COMPLETE is COMPLETE_ALREADY |
| REBT1 | 40 | testRebootValid (st_reboot.py) | after the server restarts, the old clientid's CLAIM_PREVIOUS is STALE_CLIENTID and a new clientid's CLAIM_PREVIOUS reclaims |
| REBT3 | 40 | testRebootWait | halfway through the grace period the old clientid's CLAIM_PREVIOUS is STALE_CLIENTID; after the grace period a new clientid's CLAIM_PREVIOUS is NO_GRACE |
| REBT10 | 40 | testRebootMultiple | two server restarts in a row, each reclaim through a new clientid |
| REBT11 | 40 | testGraceSeqid | passes at knfsd's default grace of 90 s (it failed identically on both exports at 10 s, where the second OPEN came after grace); the test asserts: after one reclaim, a plain OPEN is GRACE twice during the grace period and OK after it; the client advances the open seqid on GRACE (nfs4lib.py: advance_seqid), so the later OPENs also expect the server to have counted it |
| REBT1 | 41 | testRebootValid (st_reboot.py) | after the server restarts, CREATE_SESSION with the old clientid is STALE_CLIENTID and a new client's CLAIM_PREVIOUS reclaims, then RECLAIM_COMPLETE |

Not covered by the reboot and reclaim groups:

- A "reboot" is a knfsd bounce (rpc.nfsd 0, then the restart with the same
  args), not a guest reboot, and the dcfs daemon is not restarted. The
  runner's serverhelper serves no other request than "wait-grace-end" (above).
- Lock reclaim: no test in the pinned tree sends LOCK with reclaim set (every
  LOCK passes FALSE); the reclaim tests above reclaim opens only.
- The nfs4.0 codes not listed: REBT2 (testManyClaims, five clientids), REBT5
  (testEdge1, reclaim after a lease expiry with a second client interfering,
  expecting NO_GRACE or RECLAIM_BAD), REBT6 (testEdge2, a double reboot),
  REBT7 (testRootSquash, which needs root, AUTH_SYS and a root-squashing
  export -- under the runner's no_root_squash export it would be
  UNSUPPORTED) and
  REBT8 (testValidDeleg, the reclaim of a read delegation, which needs the
  delegation tests the list does not name).
- The nfs4.1 codes not listed: REBT2a/b/c and REBT3a/b/c (10, 100 and 1000
  clients; the latter a double reboot), REBT4a/b/c (a double reclaim, 10, 100
  and 1000 clients) and REBT5 (testRebootWithLateReclaim, 42 files,
  reclaiming after sleeping lease_time - 5).

## Lock tests outside these groups

These send LOCK or LOCKU but are not in the list, so they run on neither
export. The pinned nfs4.1/server41tests has no LOCK, LOCKT or LOCKU group
and sends no LOCKT: the listed lock, test and unlock behaviour is checked
over NFSv4.0 only.

| code | NFSv4 | pynfs test | what it asserts about locks |
|---|---|---|---|
| RPLY5 | 4.0 | testLock (st_replay.py) | a LOCK sent again with the same xid gets the first reply's status |
| RPLY6 | 4.0 | testLockDenied | the same for a LOCK that was DENIED |
| RPLY7 | 4.0 | testUnlock | the same for a LOCKU |
| RPLY8 | 4.0 | testUnlockWait | a LOCKU after twice the lease is OK or EXPIRED, and so is its replay |
| CLOSE9 | 4.0 | testTimedoutClose2 (st_close.py) | CLOSE of a locked file after twice the lease and another client's open is EXPIRED |
| OPEN20 | 4.0 | testFailedOpen (st_open.py) | LOCK and LOCKU still work after another client's denied OPEN |
| DELEG7 | 4.0 | testIgnoreDeleg (st_delegation.py) | a second open-owner's READ lock and unlock succeed after the delegated open is closed |
| OPDG11 | 4.0 | testOpenDowngradeLock (st_opendowngrade.py) | sends a LOCK between an open and a downgrade without checking its result |
| REBT5, REBT6 | 4.0 | testEdge1, testEdge2 (st_reboot.py) | described under reboot and reclaim above |
| CSID2, CSID4 | 4.1 | testLockLockU, testLockWriteLocku (st_current_stateid.py) | LOCK and then LOCKU through the current stateid in one compound are OK (CSID4 writes between them) |
| COUR1 | 4.1 | testLockSleepLockU (st_courtesy.py) | LOCKU after twice the lease is OK (BADSESSION is WARNING) |
| COUR2 | 4.1 | testLockSleepLock | after the lease plus 10 s a second session takes a conflicting lock |
| CALLBACK1 | 4.1 | testCbNotifyLockExpiredClient (st_callback.py) | a waiting client gets CB_NOTIFY_LOCK when the holder closes; it asks the serverhelper to expire a client, which the runner does not serve |
| DSESS9006 | 4.1 | testDestroyLockConfRace (st_destroy_session.py) | nothing: the pinned function is only its docstring |

## What pynfs does not cover

- NFSv3 and NLM. There is no NFSv3 server test suite in the pinned tree: its
  nfs3.x XDR is generated and used by a client library (nfs3client.py, which
  dataserver.py imports), and the runner starts knfsd with --no-nfs-version
  3 --nfs-version 4. NFSv3 locking (the NLM protocol) is therefore not
  covered by pynfs at all.
- Delegations. nfs4.0/servertests/st_delegation.py exists, but no delegation
  code is in the list (REBT8, which reclaims a read delegation, is left out
  for that reason).
- GSS and Kerberos. nfs4.0/servertests/st_gss.py exists, but no GSS code is
  in the list; the guest has no Kerberos setup, and the suite authenticates
  as AUTH_SYS uid 0 (hence no_root_squash in the export options).
- The client testers. nfs4.1/testclient.py runs client41tests/, which test a
  client; the differential runs the server suites only.
- The bundled server. nfs4.1/nfs4server.py is a Python NFSv4.1 server for
  testing clients; it is not used.
