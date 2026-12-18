# UML time-travel=ext for deterministic disk I/O

Researched by: Sonnet 5.5 (2026-12-14)
Fact-checked by: Claude Opus 5.5 (dcfs-fact-checker), 2026-12-16;
corrections applied

Decision (russ, 2026-12-14): make UML time-travel guests deterministic with
disk I/O by following upstream's external mode, `time-travel=ext`, not a
local idle patch.

Nothing was built or run for this note. Every statement about a kernel is
from reading source (Linux v7.3-rc7, a local clone of the kernel; the
repo's build is 6.18.55, and `um_timetravel.h`, `time.c` and
`virtio_uml.c` carry the shared memory commit `bfb80d8bc92f`, in v6.11,
so 6.18 has it). The kernel claims were fact-checked against v6.12, v6.18
and v7.3 sources on 2026-12-16.
Statements marked "not verified" are still unchecked (usfstl's layout and
licence, `qemu-storage-daemon`, the QEMU RFC). A fetch of the QEMU
list thread (lore.kernel.org, vhost-user-sim RFC) was refused with HTTP 403;
what is said of it comes from a search summary only.

## Summary

- `time-travel=ext` alone does not fix the disk. The guest's clock moves only
  when the controller says so, but the controller cannot see a `ubd` I/O
  thread; with one guest it would grant the next timer at once, as basic mode
  does. Something that knows an I/O is in flight must hold the clock. In
  upstream's design that something is the device, as a participant of the
  calendar.
- Recommended: Option B, virtio-blk over vhost-user (`virtio_uml`), with the
  backend and the controller in one C++ process, one per guest. The kernel
  needs no patch; the existing `time_travel_add_irq_event` path in
  `virtio_uml.c` does what the decision wants, and the disk becomes `/dev/vd*`
  as under QEMU. Cost: a vhost-user-blk backend of about 700 lines (no
  existing backend speaks the time messages) and a controller of about 300.
- Option A (a `ubd` time-travel handler) is smaller in the kernel (about 60
  lines) but is a local patch in all but name: upstream `ubd` has no such
  hook, and the controller still has to learn of the I/O. It is the fallback.
- Goal (russ, 2026-12-14): a verdict that is a function of its inputs, so
  the cache key is accurate, with each interleaving its own target. Section
  3a lists what can still differ between two runs and how each is pinned;
  3b designs the schedule input (a schedule file or a seed) and says what
  the guest kernel lets a controller decide.

## 1. How time-travel=ext works

Sources: `include/uapi/linux/um_timetravel.h`, `arch/um/kernel/time.c`,
`arch/um/kernel/irq.c`, `arch/um/include/shared/irq_kern.h` (Linux
v7.3-rc7).

**Command line.** `time-travel=ext:[ID:]SOCKET` (`time_travel_connect_external`
in `time.c`). The guest connects to a Unix socket and sends
`UM_TIMETRAVEL_START` with the ID (default -1). A failed connect panics the
guest.

**Messages.** Every message is a 16-byte `struct um_timetravel_msg` (`op`,
`seq`, `time` in ns). The guest is the only one who asks; the controller (the
header calls it the calendar) answers. The ops, from the header's
`enum um_timetravel_ops`:

| op | direction | meaning |
|---|---|---|
| `START` | guest to controller | connect; ACK carries two fds and a client ID in the low 16 bits of `time` |
| `REQUEST` | guest to controller | "run me at this time"; only the latest request counts |
| `WAIT` | guest to controller | the guest is idle until its request; the controller must answer `RUN` later |
| `GET` | guest to controller | ACK carries the current time |
| `UPDATE` | guest to controller | the guest's time, sent before it kicks another party |
| `RUN` | controller to guest | go; `time` is the new current time |
| `FREE_UNTIL` | controller to guest | the guest may schedule itself freely before this time |
| `GET_TOD` | guest to controller | time of day at boot |
| `BROADCAST` | both | a message the guest prints |

In message mode (no shared memory) `WAIT` is ACKed too, and the guest
ACKs `RUN` (`time_travel_handle_message` ACKs `RUN`, `FREE_UNTIL` and
`BROADCAST`), so the controller loop must read the ACK to each `RUN`. A
wrong `seq` panics the guest (`time_travel_ext_req`). A `RUN` or `GET`
time below the guest's current time panics ("time goes backwards").

**What the guest does when idle.** `time_travel_sleep` asks
`time_travel_update_time` for `S64_MAX`; the guest's own timer events sit on
its event list. `__time_travel_update_time` calls `time_travel_ext_request`
and, if the request is not inside the `FREE_UNTIL` window,
`time_travel_ext_wait`. That sends `REQUEST` (earliest event) and `WAIT`, then
loops in `time_travel_handle_message` until a `RUN` arrives; only then does
`time_travel_set_time` move the clock. Between `WAIT` and `RUN` the guest
reads nothing but the controller socket and (in signal context) the fds that
have a time-travel handler. The panic `time-travel external link is broken`
follows a closed socket.

**Shared memory** (`bfb80d8bc92f`, Johannes Berg, 2024-07-02, v6.11). If the
`START` ACK carries a memfd, the guest maps `struct um_timetravel_schedshm`
(version 2, 4096-byte header, then one 128-byte slot per client:
`time_travel_setup_shm`). Current time and `free_until` live there, a client
posts its request in its slot with `FLAGS_REQ_RUN`, and `WAIT` and `RUN` get
no ACK. Even with one client, shared memory replaces `GET`, `UPDATE` and
`REQUEST` too (`CAP_TIME_SHARE`): the controller must then maintain
`current_time`, `running_id` and `free_until` and watch `req_time` and
`FLAGS_REQ_RUN`. A controller that wants the message protocol must still
send two fds with the START ACK. Sending no fds is undefined behaviour:
`os_rcv_fd_msg` in `arch/um/os-Linux/file.c` leaves the caller's `fd[]`
uninitialised, and
`arch/um/kernel/time.c:time_travel_handle_message` (Linux v6.18.0) closes
the garbage. For the message protocol send a memfd of at least 4096 bytes
whose version is not 2; `time_travel_setup_shm` falls back cleanly
(`arch/um/kernel/time.c:time_travel_setup_shm`, Linux v6.18.0). A valid
version-2 memfd switches the guest to shared-memory mode.

**A device places its completion at a virtual time.**
`um_request_irq_tt` (`irq_kern.h`, `irq.c`) takes an irq, an fd, a type, a
handler, flags, a name, a `dev_id` and a `timetravel_handler`. In
`TT_MODE_EXTERNAL`, when the fd becomes readable, the SIGIO handler first
runs `timetravel_handler`, with the irq, the fd, `dev_id` and the event,
even with interrupts off or the guest idle
(`sigio_run_timetravel_handlers` in `os-Linux/signal.c`). The handler reads
the fd and calls `time_travel_add_irq_event(ev)`, which does `GET` and queues
`ev` at the current time. The comment in
`arch/um/include/shared/irq_kern.h:um_request_irq_tt` (Linux v6.18.0)
requires adding the event before
the device ACKs on its own socket; the regular `handler` runs later, from
the event, in
guest context. `time_travel_add_irq_event` models no latency: its own comment
says "we could model interrupt latency here". So the completion time is the
guest's time at the moment the notification is handled, which is the time the
controller holds the guest at.

**virtio_uml.c as the example.** `vhost_user_init_slave_req` registers the
backend-request pipe with `um_request_irq_tt` and
`vu_req_interrupt_comm_handler` (Linux v7.3-rc7,
`arch/um/drivers/virtio_uml.c`). `vu_req_read_message` handles
`VHOST_USER_SLAVE_VRING_CALL`, records the queue in `vq_irq_vq_map`, calls
`time_travel_add_irq_event`, then sends the reply. `vu_notify` (guest kicks the
device) calls `time_travel_propagate_time()` (an `UPDATE`, sent only in message
mode) and then kicks. Without `VHOST_USER_PROTOCOL_F_INBAND_NOTIFICATIONS`
the kick is a write to the kick eventfd; with it (required, see below)
the kick is an in-band `VHOST_USER_VRING_KICK`
(`arch/um/drivers/virtio_uml.c:vu_notify`, Linux v6.18.0).
Waiting for vhost-user replies uses `time_travel_wait_readable`, which
polls both the device fd and the controller socket
(`__time_travel_wait_readable`), so a controller message cannot be starved.

## 2. Controllers

**usfstl** (`github.com/linux-test-project/usfstl`, BSD-3-Clause, Intel;
Johannes Berg is its author). The README says it has "a global scheduler for
the `time-travel=ext:...` protocol", under `control/` (`main.c`, `main.h`,
`net.c`, a `Makefile`; C), and adds "a few extensions to the vhost-user
protocol" for time-independent simulation of virtio devices. `control/`
simulates virtio-net, not block. Its library part (`src/`, `include/`) has the
scheduler and vhost-user device code; the repo also has `CMakeLists.txt` and
`core.mak`. Whether `control/` builds alone without the rest was not
checked; the file list suggests it needs `src/`. Not verified: the exact
vhost-user extension message numbers; read `include/usfstl/` and
`src/vhost*` before step 1. Its licence is compatible with a test-only
dependency, as GPL xfstests already is (`third_party/xfstests/README.md`).

**Others.**
- The UML kernel documentation
  (`Documentation/virt/uml/user_mode_linux_howto_v2.rst`) describes
  `time-travel` but not a controller.
- Search results point to wmediumd (Android's `external/wmediumd`), a wireless
  simulator built on usfstl with its `schedctrl.c` client, and to a QEMU RFC,
  "contrib: add vhost-user-sim" (2019). I found nothing saying it merged; the
  thread was not readable (403).
- QEMU has no `time-travel` support; it is not a controller.
- I found no other maintained controller. The protocol is small enough that
  every user writes its own.

**A minimal controller of our own.** One guest, one device, in one C++
process (`tools/` is frozen, so it would live under `test/qemu/`). Because
the device is in the same process, the controller knows every pending event
without a second client. The state is `now`, the guest's latest `REQUEST`
time, and a sorted list of device completions (time, action). The loop:

1. `accept` the guest; on `START` reply `ACK` with `time` = client ID 0 and a
   memfd of at least 4096 bytes with a version other than 2 (message mode;
   a version-2 memfd would switch the guest to shared-memory mode) plus the
   logfd (an `/dev/null` descriptor is enough: the guest closes it).
2. Poll the guest socket and the device fds. On `GET` reply `ACK` with
   `now`. On `UPDATE` set `now` to the message time (the guest only moves
   forward) and ACK; a kick seen next is stamped `now`. On
   `REQUEST` store it and ACK. On `GET_TOD` reply with a fixed epoch (chosen
   once, so dates in the guest are deterministic too).
3. On `WAIT`, loop: the next point is the smaller of the guest's request and
   the earliest completion. If it is a completion, set `now` to its time, run
   it (see section 3: write the vring, send `VRING_CALL`), and the guest (in
   its wait loop, via the time-travel handler) answers with `GET`, which the
   controller serves, and the new `REQUEST`; recompute. If it is the guest's
   request, set `now` and send `RUN(now)`, then read the guest's ACK of it.
4. Never send `FREE_UNTIL` in the first version: the guest then asks for
   every step. It costs messages, not correctness.
5. A closed guest socket ends the controller with the guest's exit status; a
   closed device socket is a test failure.

Rough size: 300 lines plus a unit test of the loop against a fake guest
(pure sockets, runs on the host: no root, no UML).

## 3. The block device

### Why `ubd` alone is not enough

`ubd_kern.c` (v7.3-rc7) hands each request to a host thread (`io_thread`)
over a pipe and takes the completion from the pipe through `um_request_irq`
(`ubd_intr`). That is a plain irq: there is no time-travel handler, and the
file has no mention of time travel. Under `ext` the guest, once idle, sends
`WAIT`; the controller grants the next timer immediately; the I/O thread
finishes in real time whenever it finishes. So the clock still depends on
host speed, the failure measured in generic/192.

### Option A: a time-travel handler in ubd

Change `ubd_kern.c` to register its pipe with `um_request_irq_tt`, and make the
handler call `time_travel_add_irq_event`, with a latency added by a new helper.
That fixes the handling of completion but not the hold: the guest is in `WAIT`
before the I/O thread answers. A hold needs either (a) the guest side to refuse
to `WAIT` while `ubd` has requests in flight, by calling
`__time_travel_wait_readable(thread_fd)` first (a hook in `time_travel_sleep` or
in `ubd_queue_rq`), which is the "local idle patch" in other words; or (b) the
I/O thread to tell the controller, which means giving `ubd` a second socket.
Size: about 60 lines for (a), 200 for (b). Upstream: `virtio_uml` is the in-tree
user of `um_request_irq_tt`; `ubd_kern.c` has no time-travel code and I found no
list thread for a patch. I rate its chance of upstreaming as low; it would also
be carried over the pinned 6.18.55 as a `patches` entry in
`third_party/linux/BUILD.bazel` (as `0001-um-stub-static-stack.patch` already
is).

### Option B: virtio-blk over vhost-user

`virtio_uml` (`virtio_uml.device=<socket>:<virtio_id>[:<platform_id>]` on
the kernel command line, where the ID is the virtio device type, 2 for
blk: two disks use the same id and different sockets;
Kconfig `VIRTIO_UML`, per `third_party/linux/uml/baseline.config` an option
the repo does not set today) makes the guest talk vhost-user to a backend
process on a Unix socket. The path of one I/O under `ext`:

1. The guest queues a request and `vu_notify` sends `UPDATE(t)` to the
   controller (message mode only), then an in-band `VHOST_USER_VRING_KICK`;
   with `REPLY_ACK` this blocks the guest until the backend replies. `t` is
   the I/O's submit time.
2. The backend (in the controller process) sees the kick, reads the request
   from the shared vring, does the real `pread`, `pwrite` or `fsync` on the
   image synchronously, and records a completion at `t + latency`. The
   latency is a constant per kind (read, write, flush). It is a chosen
   virtual time, so generic/192's atime deltas are exact.
3. Until `t + latency` the controller lets the guest run, and does not grant a
   `RUN` past it (the controller gates every `RUN`; with `FREE_UNTIL` never
   sent, the guest `REQUEST`s and `WAIT`s for every advance).
   At that time it puts the used-ring entry in place and
   sends `VHOST_USER_SLAVE_VRING_CALL` on the backend-request fd.
4. The guest's handler `vu_req_interrupt_comm_handler` runs in signal
   context, asks the controller for the time with `GET`, queues the interrupt
   event at that time and ACKs; the controller then sends `RUN`.

No kernel patch is involved; steps 1, 3 and 4 are the in-tree code.

**INBAND_NOTIFICATIONS is a requirement.** In
`arch/um/drivers/virtio_uml.c:vu_setup_vq_call_fd` and `vu_setup_vq`
(Linux v6.18.0), without `VHOST_USER_PROTOCOL_F_INBAND_NOTIFICATIONS` and
`SLAVE_REQ` the call fd is a plain pipe registered with `um_request_irq`
(no time-travel handler), so completions arrive unstamped, in real time.
With INBAND, `kick_fd` is -1, no `SET_VRING_KICK` or `SET_VRING_CALL` is
sent (`vu_setup_vq`), and the call arrives as `SLAVE_VRING_CALL` on the
backend-request fd. `VHOST_USER_SUPPORTED_PROTOCOL_F`
(`arch/um/drivers/vhost_user.h`) is MQ, REPLY_ACK, SLAVE_REQ, CONFIG,
INBAND_NOTIFICATIONS; the feature came in commit `dd9ada562724` (v5.7).
The order in steps 3 and 4 (the handler adds its event before the device
ACKs, so the controller must not send
`RUN` until it has the guest's reply) is from the comment on
`um_request_irq_tt`; step 1 of section 6 settles it on a real guest.

**Backends that exist.**
- `qemu-storage-daemon --export type=vhost-user-blk` (QEMU docs) is a full
  vhost-user-blk server, with real threads and real timing. It knows nothing
  of the time messages, and the controller cannot see when it finishes (the
  completion goes straight to the guest over the backend-request fd). So it
  would hold the clock only if the controller blocked every `WAIT` until a
  call arrived, a time bound in disguise, and the call can come before or after
  the guest's `GET`. Not usable without a proxy.
- usfstl's `control/` (virtio-net) and its vhost-user device library speak
  the time messages, but I found no block device. Reuse its protocol code
  as a reference, not a binary.
- `virtio_uml.c` handles `CONFIG_CHANGE` and `VRING_CALL` and rejects
  `IOTLB` and `HOST_NOTIFIER`. The usfstl README says its vhost-user
  extensions are "implemented here and in the User-Mode-Linux virtio
  driver": `INBAND_NOTIFICATIONS` is that extension.

So the backend is ours: vhost-user's control plane (`GET_FEATURES`,
`SET_FEATURES`, `SET_OWNER`, `SET_MEM_TABLE` with a mapped memfd,
`SET_VRING_NUM/BASE/ADDR` (no `KICK`/`CALL` under INBAND, see above),
`GET_PROTOCOL_FEATURES`,
`SET_SLAVE_REQ_FD`, `GET_CONFIG`) plus a split-virtqueue loop for
`VIRTIO_BLK_T_IN`, `OUT`, `FLUSH` and `GET_ID`, plus the capacity in the
config space. About 700 lines of C++, tested against the real guest.
`virtio_uml` only negotiates what it needs: no multiqueue, no indirect
descriptors required; a device that offers the minimum features is enough.

### Recommendation

Option B. The reasons:

- It uses only upstream, in-tree kernel code. A 6.18 to 6.19 move or a 7.3
  kernel (the repo already carries `uml-scratch/linux-7.3`) costs nothing extra.
  Option A is a patch to keep alive.
- The clock is held by a mechanism the kernel documents (the header and
  `irq_kern.h`), not by a reading of how the idle path happens to work.
- The completion time is chosen, not measured. That is the property the decision
  asks for and the one a kernel-facts test can pin.
- The guest's disk becomes `/dev/vd*`, so `virtio_disk_names` tests and the `vd`
  links `uml_guest.cc` makes become unnecessary, though a disk's counters come
  from the virtio-blk driver's `/proc/diskstats` rather than `ubd`'s.
  `disk_counters_test` (100 reads, 12800 sectors, in both) should still hold.
- Risks of B: the guest has four virtio devices at most
  (`design-virtio-device-limit.md` in `docs/rules/design/`; check it counts
  vhost-user devices the same); the vhost-user backend must be exactly right or
  the guest hangs; a second device (the rootfs disk) needs a second socket and a
  second ID. If the controller's code for the first disk is done, the second is
  a table entry.

Fall back to A (a) only if step 2 finds that `virtio_uml` cannot be held
reliably.

## 3a. Determinism as the goal

russ, 2026-12-14: "The tests should be made deterministic, so the cache key
is always accurate. If the test is timer reliant or relies on the
interleaving of two timers, all possible interleavings of those timers
should get added as separate tests with their own cache keys."

So the aim is stronger than "generic/192 passes 10 of 10". A UML guest run
should have a verdict that is a function of its inputs: the kernel, the
initramfs, the disk images, the command line, the test binary and, new, the
controller's schedule. Then Bazel's cached result is right for the same
key, and a flaky pass cannot be cached. With one vCPU (6.18's UML has
`NR_CPUS` 1), a virtual clock and completions at chosen virtual times,
these are the sources of difference between two runs of the same inputs, and
how each is pinned. "Pinned" is a claim to test (step 2), not a fact yet.

| source | what moves | how it is pinned |
|---|---|---|
| Disk completion order and time | with a host I/O thread, the host decides | Option B: the backend does each request synchronously in the controller's one thread and delivers the completion at the controller's chosen time. No host thread races. This is the main change. |
| Several requests in flight | the order the backend picks | the backend takes them in avail-ring order and completes them in the order the schedule names (section 3b); no unordered `poll` over eventfds |
| The rootfs on `ubd` | its completions are untimed host events | move every disk to virtio-blk (open question 4). The root is an initramfs today (`rdinit=/init`), so only the test's disks matter; check in step 2 that nothing reads `ubd` after boot |
| The console (`con0=fd:0,fd:1`) | a host pipe's SIGIO arrives in real time through `um_request_irq`, which has no time-travel handler | `arch/um/drivers/line.c:line_setup_irq` (Linux v6.18.0) registers `IRQ_READ` and `IRQ_WRITE` with plain `um_request_irq`; write-ready fires on `EAGAIN` (`flush_buffer`), so a full host pipe gives a real-time irq. The fixes (no irq, or a time-travel handler) are not shown to be possible; step 2 must find out |
| Other host fds with plain irqs | any `um_request_irq` fd | list them in step 2 from `/proc/interrupts` of a booted guest; each must be quiet or get a time-travel handler |
| Guest RNG | `setup_arch` in `arch/um/kernel/um_arch.c` calls `os_getrandom` and `add_bootloader_randomness` with host entropy, so `/dev/urandom`, ASLR and the stack canary differ per run | the kernel has no switch. This is the one place a patch looks necessary: skip the host seed under `time-travel=ext` (about 3 lines; plausibly upstreamable as "reproducible simulation"). Without it, no random value may reach a verdict; `test/qemu/guest/init` (lines 88-96) leaves `kernel.randomize_va_space` at the default 2 on purpose. Open question 7 |
| Guest clocksource and wall time | `timer_read`, `time_travel_start` | in `ext`, `GET_TOD` gives the start and the controller returns a fixed epoch (the schedule's `epoch`). `time_travel_time` moves only by events and by `time_travel_update_time_rel(TIMER_MULTIPLIER)` on each clock read, a function of the guest's own execution |
| Time spent in userspace | none passes: userspace runs in zero virtual time | deterministic by construction. The one nudge, `CONFIG_UML_MAX_USERSPACE_ITERATIONS` (from v6.13, commit `0b8b2668f998`, so absent in 6.12; default 10000 kernel/user switches, then a jiffy), counts guest events only, so it is deterministic, but it is part of the kernel config and so of the cache key |
| Preemption | the tick is a guest timer at fixed virtual times | deterministic given the same guest history; the controller cannot add preemption points (section 3b) |
| `mem=` and page allocation | allocation order | fixed by the same history on one CPU; `mem=` is in the key |
| The host | cpu count, load, `getrandom` as the controller sees them | the controller reads none of them for its decisions; its schedule file is an input |

The proof is a test of the property: boot the same guest twice with the same
schedule and compare a log the guest keeps of its clock at every disk
completion and the console's bytes; they must be byte-equal (step 2). A
difference names the leak.

## 3b. Schedule control

With one vCPU the guest cannot overlap two things in real time, and the test
shapes that need overlap (stress tests with several workers, `fault_ace`'s
racing operations, two requests in flight) lose the overlap that made them
worth running. The ruling answers it: the schedule becomes an input, and
each interleaving that matters is its own Bazel target and cache key.

**What the guest kernel lets a controller decide.** From `time.c`,
`irq.c` and `virtio_uml.c` (v7.3-rc7):

- *When each external event happens*, in virtual time: when the controller
  sends `VRING_CALL` and then `RUN`. This is the free choice. For two
  requests in flight, it fixes which completes first and how far apart.
- *When the guest wakes from idle*: the `RUN` time, never earlier than the
  guest's own request and never past the next completion the controller
  owes.
- *The time of day* (`GET_TOD`) and the clock's start.
- *Whether to let the guest run on its own* (`FREE_UNTIL`), a performance
  choice that does not change the order of events.

**What it does not let a controller decide.**

- The order of the guest's own timers when two are due at the same virtual
  time: `__time_travel_add_event` keeps insertion order for equal times (it
  inserts before a later time, and after equal ones except for two on-stack
  events), so the order is the guest's history. To get the other order the
  test must make the guest arm them in the other order, or offset one by a
  nanosecond: a test input, not a controller input. The "two timers"
  interleavings are therefore enumerated by the test (one target per
  arming order or offset); the controller cannot reorder them.
- Preemption points. Userspace consumes no virtual time; the scheduler tick
  fires only when the guest's clock moves (a clock read, `um_udelay(1)` after
  an erroring syscall in `arch/um/kernel/skas/syscall.c`, idle, and the
  `UML_MAX_USERSPACE_ITERATIONS` jiffy). A controller cannot interrupt a
  process at a chosen instruction. A data race between two CPU-bound
  threads is not enumerable here; races that cross a blocking point (a
  disk wait, a sleep, a pipe) are, because there the controller's wake-up
  order is the schedule.
- Which task runs first when two wake together: the guest scheduler's
  choice, a function of the history.

So the enumerable schedules are: orders and gaps of device completions, and
the position of those completions among the guest's timers (before, equal
to, or after a given timer). That covers "this request before that one",
"a flush racing a write", and "completion versus a 5 s timer" (the
generic/192 shape).

**The controller's interface.** Everything the controller decides comes from
one input, a schedule file, named on its command line:
`uml_timectl --schedule=FILE --images=... --socket=...`. The file is plain
text, one rule a line, read once:

```text
# completion latency by kind, in virtual nanoseconds
latency read  80000
latency write 120000
latency flush 2000000
# the Nth request the guest submits since boot (from 0) completes before
# the Mth; unlisted requests complete in submit order at the latencies above
order 3 before 2
complete 5 at +50000000      # N-th request, offset from its kick
epoch 1700000000             # GET_TOD
```

A rule that cannot be honoured (an index never submitted) makes the
controller exit non-zero with a message: the schedule is then a test of its
own. The schedule file is an input of the target, so its digest is in the
cache key. In the Bazel macro, `schedule = "name.sched"` (a file label) or
`schedules = {"a_first": "a.sched", "b_first": "b.sched"}` declares one
target per entry (`<name>_<key>_uml`), as `qemu_cc_test` already declares a
target per file system.

**What was built (2026-12-17, step 9's first piece).** Not the file above:
one rule kind, `order N before M`, given inline as the target's
`time_travel_schedule` string (rules split by newline or `;`) and passed to
uml_time_travel_host as `--schedule`; latencies stay flags, and
`complete N at +offset` and `epoch` lines are not built. N and M count the
requests the guest submits since boot, across all disks (a kick is a synchronous
round trip, so the count follows the guest's order). A held request is
scheduled when its predecessor completes, at its own due time or then,
whichever is later. A cycle is refused before READY; a rule unmet when the
guest ends fails the run with DataLoss naming it, and the SIGTERM report
names it too, because a guest blocked on a held read ends only at the
Bazel limit (the controller cannot tell blocked from not yet submitted
without a deadline). Targets: `time_travel_schedule_write_first_test_uml`
and `time_travel_schedule_read_first_test_uml`, each a write and a read
whose natural order is the opposite of its rule.

**Selectors (2026-12-17, for the sqlite_durability slices).** A rule side
is `N` or `disk D read|write|flush K`, K counted per disk and kind in the
guest's submission order (test/qemu/request_selector.h; the later
`cut at` reuses it). There is no `fua` kind: v6.18 virtio_blk.c sends
only `VIRTIO_BLK_T_FLUSH` and never sets `BLK_FEAT_FUA`, so
block/blk-flush.c sends a FUA write as a write and then a flush. GET_ID
and malformed requests count only in `N`. A request that waits for itself
through its two names fails the kick at once with the path. A write
racing its own flush on one disk is not visible to the guest (the held
write completes at the flush's instant and both interrupts are handled
before any task runs), so that class is tested at the device; the
cross-disk class runs end to end in
`time_travel_cross_disk_{unruled,ruled}_test_uml`.

**Write cache and cut, b1 (2026-12-17).** With a `cut` rule in the
schedule, each disk's store holds completed writes in memory (without
one it writes through, as before). A FLUSH persists the writes completed
before it was submitted (the virtio-blk rule).
`cut at SEL keep {disk D write K [sectors A-B ...], ...}` fires when SEL
is submitted: the host
writes each image as its persisted data plus the kept writes (completed
ones in completion order, then writes in flight at the cut, copied from
guest memory), refuses a bad keep-set before writing any image, ends the
run and exits 3. Tear granularity is the 512-byte sector. Until b2 boots
again from the cut images and judges a cut boot, the macros refuse
`cut`. b2 also carries the review's open points: close only the
time-travel socket at the cut, count a gtest `: Failure` line, pin the
dead-link panic text in kernel_facts, and a marker the guest prints
before the cut.

**Reboot from the cut, b2 (2026-12-17).** A target with a `cut` needs
`uml_boots = 2` and a seed. Boot 1 runs to the cut; boot 2 starts from
boot 1's cut images (disks, raw vda, rootfs) with no schedule, the same
seed and the kernel word `dcfs_after_cut`, and is judged as any boot. At
the cut the host answers the kick, shuts down only the time-travel
socket (the guest then panics "time-travel external link is broken",
v6.18 arch/um/kernel/time.c:time_travel_handle_message), and waits until
the guest has closed both channels of every disk; ECONNRESET on a device
channel after the cut is the guest's exit. The run ends as a cut only
then; any other end after the cut fails it. The cut boot passes only if
the guest printed `DCFS-CUT-ARMED` (ArmCut() in test/qemu/guest/cut_arm.h,
which first prints the kernel log's out-of-memory and oops lines, since a
cut boot never reaches guest/init's reports) before its first kernel
failure, that failure is the dead-link panic, and no gtest failure, exit
or invariant line appeared. The panic text is pinned by the guest-observed
`time_travel_cut_test_uml` (one UML kernel, so no kernel_facts series),
which keeps write 1 of two and finds only it after the reboot. A cut
boot's kernel also gets `panic_on_warn=1`, so a WARNING between the
marker and the cut panics with other text and fails the boot. ArmCut
reads the log through KernelLog() (test/qemu/guest/kernel_log.h, shared
with the kernel_oops tool), and its OOM words are checked against
guest/init's. Before a cut, ECONNRESET on a device channel still fails
the run.


**Count first, and over 100 go to russ.** russ, 2026-12-14: "If a tests's
nondeterminism has more than say 100 possible interleaving states, come to
me to discuss". So before any schedule is enumerated, the interleavings of
the test are counted (the dry run's trace below gives the count: the product
over its choice points of the permutations of each in-flight set, times the
completion-versus-timer positions). Up to about 100, each is a separate
target as planned. Above that, the test goes to russ before any choice is
made: no sampling, no seed and no bound (the `shuffle` seed below is for
what he decides after that talk, not a way around it). The count is part of
a schedule set's check, so a change that pushes a test over 100 fails it.
Known candidates to count first, since they may be over 100:
`sqlite_durability`'s write orders and the stress tests' schedules.

**Enumerating the distinct schedules of a small scenario.** Two passes. A
dry run with no rules (completions in submit order at the default
latencies) writes a trace of each point where the controller had a choice:
a set of two or more requests in flight, or a completion that fell within
some gap of a pending guest timer. A generator then writes one file per
distinct total order of each in-flight set (all permutations for up to 3;
larger sets keep a few named schedules) and per completion-versus-timer
position. Generated files are checked in, as the pynfs baselines and
`formal/trace_tests/` logs are, and a test checks that the checked-in set
equals what the dry run enumerates, so a change that adds a choice makes a
missing schedule fail. `n` requests in flight give `n!` schedules, which is
why a large stress test keeps a seed instead.

**A seed for the large case.** `shuffle` in the file with `--seed=N` picks
the completion order among in-flight requests from a PRNG with a documented
algorithm (e.g. PCG32), so the order is a function of the seed in any
build. Each seed is a target for as many seeds as the budget allows; a
failing seed is a regression case by itself. Exhaustive where small,
sampled with a replayable seed where large.

**Prior art, and what carries over.** Cited from memory of the sources; I
did not fetch them.
- *Deterministic simulation testing.* FoundationDB runs its system in one
  thread under a simulator that orders events from a seeded PRNG and
  injects faults (Zhou et al., "FoundationDB: A Distributed Unbundled
  Transactional Key Value Store", SIGMOD 2021, on simulation; Will Wilson,
  "Testing Distributed Systems w/ Deterministic Simulation", Strange Loop
  2014). TigerBeetle's VOPR does the same for its replicated state machine,
  with a seed per run, a simulated clock and a simulated disk (TigerBeetle
  documentation on the VOPR). Carries over: a seeded schedule of
  completions and a printed seed that replays. Differs: they simulate the
  whole system; here the real kernel runs and only the device and clock are
  simulated, so the schedule space is the device's.
- *Systematic concurrency testing.* CHESS (Musuvathi et al., "Finding and
  Reproducing Heisenbugs in Concurrent Programs", OSDI 2008) enumerates
  schedules under a preemption bound; most bugs need few preemptions.
  Carries over: enumerate all schedules of a small scenario, bounded by the
  number of reordered pairs. Differs: CHESS controls preemption points; a
  controller here cannot (above), so the controlled choices are completions
  and timers only.
- *usfstl's scheduler* (`control/` and `src/` of
  `github.com/linux-test-project/usfstl`): a global calendar over clients
  and devices that decides the order of runtimes, the model of a controller
  that owns the schedule. I read its README only; whether it takes a
  schedule as input is not verified.

## 4. Integration here

What exists (read in lane-104 at main `cb7c09844`):

- `third_party/linux/uml.bzl` defines `uml_kernel` (arguments `name`, `tarball`,
  `config_fragments`, `patches`); the repo's 6.18.55 kernel is
  `//third_party/linux:uml_6_18` with `0001-um-stub-static-stack.patch`.
  Fragments are `third_party/linux/uml/*.config`. `baseline.config` lists
  `VIRTIO_MENU`, `VIRTIO_BLK`, `VIRTIO_NET`, `VIRTIO_CONSOLE` as left out on
  purpose; `needs.config` says `virtio_devices` and `scsi` are needs no UML
  kernel can meet, with the reason "no virtio transport but vhost-user".
  `base.config` has `CONFIG_UML_TIME_TRAVEL_SUPPORT=y`.
- `test/qemu/uml_runner.cc` builds the command line in `KernelCommand`: `mem=`,
  `seccomp=on`, `initrd=`, `rdinit=/init`, `con0=fd:0,fd:1`, then
  `KernelWords(time_travel, noisy)` (in `uml_verdict.cc`, which adds
  `time-travel`), the guest words, then one `ubdN=FILE` word per disk
  (`MakeDisks`). It `fork`s the kernel in `BootAndStream` and judges the
  console.
- `time_travel = True` on `qemu_test` and `qemu_cc_test` (with `uml = True`,
  `time_travel_refusal` in `refusals.bzl`) declares only `<name>_uml` and passes
  `--time-travel` to the runner; the test binary gets `--time-travel`.
- README, "A UML guest with time travel" (`test/qemu/README.md`), says a wait on
  time may end while host I/O is outstanding and that `time_travel_iowait_test`
  saw 20 days of uptime. Today only `idle_long_test` and
  `time_travel_iowait_test` use the flag.

What changes, by Option B:

1. **Kernel config.** `CONFIG_VIRTIO_UML=y`, `CONFIG_VIRTIO_BLK=y` (the
   latter needs `CONFIG_BLOCK`, already on), a `virtio_uml` fragment in
   `needs.config` with its reason, and the matching edits to the
   `baseline.config` comment. Build `:uml_6_18_config` alone to check that
   Kconfig keeps them (the check `uml.bzl` already runs).
2. **Command line.** In time-travel mode `uml_runner` adds
   `time-travel=ext:SOCKET` (not plain `time-travel`; `KernelWords` gets a
   `controller_socket` argument) and, for each disk,
   `virtio_uml.device=SOCKET:ID` instead of `ubdN=FILE`. Plain
   `time-travel` and `ubd` stay for runs without the new path until step 6.
3. **A controller process per guest.** `uml_runner` forks the controller
   (new `test/qemu/uml_timectl.cc`, a `cc_binary`, in the `data` of the UML
   targets) before the kernel, with a socket path under its scratch
   directory (`work`), passes the image paths, and waits for the guest's
   console verdict as today. After the guest exits, the runner `kill`s the
   controller by its checked PID (never by name:
   `docs/rules/process/kill-only-your-own.md`). Everything is a local Unix
   socket; nothing needs root; no network.
4. **Disk wiring.** `MakeDisks` makes the same images; the controller opens
   them. `guest/lib.sh`'s `disk_kernel_name` returns `vdb` under both kernels,
   and the `vd` symlink step of `uml_guest.cc` goes away for the new path.
5. **Hermetic builds.** The controller is C++ built by the repo's own
   toolchain: no new `MODULE.bazel` dependency for it. If we reuse usfstl
   code (not required), it would be one `http_archive` or `git_repository`
   with a pinned sha256 and a row in `tools/sbom/pins.json`, BSD-3 headers
   kept; russ allows `MODULE.bazel` changes.
6. **`time_travel` in the macros.** No new attribute: a test that sets
   `time_travel = True` gets the controller. A test that needs a different
   latency would be a later attribute.

## 5. Validation

1. **Kernel-facts test** (`time_travel_disk_clock_test`, in the style of
   `time_travel_iowait_test`, UML only). In the guest: open the disk with
   `O_DIRECT`, arm a timer (a `clock_nanosleep` of 10 s in a thread), then
   `write` and `fsync` one 1 MiB block, and read `CLOCK_MONOTONIC` before and
   after. Assert the clock advanced by at least the I/O's chosen latency and by
   strictly less than the timer (10 s), and that two runs of the test (the test
   runs it twice in one guest, plus Bazel's own repeats with
   `--runs_per_test=10 --nocache_test_results`) give the same delta to the
   nanosecond. The test names the latency by asking the controller (an
   environment word on the command line, `dcfs_disk_latency_ns=`, the
   controller's own value), not a literal. It must be red before (basic
   `time-travel` and `ubd`: the clock jumps to the timer under load, or the
   delta varies by run) and green after. The README paragraph that says "an idle
   guest jumps to its next timer without waiting for the ubd I/O thread" is then
   rewritten to say what the test shows.
2. **generic/192 through dcfs.** It needs `time_travel` for the xfstests guest
   rule: run `xfstests_<n>_test_ext4` and `_xfs` (and the native shard) on UML
   with the new path, 10 or more uncached runs each (`--nocache_test_results`,
   which keeps results out of the shared cache: it is a rerun on purpose),
   expecting 10 of 10. Today: ext4 failed 5 of 10, xfs 1 of 10 on `time-travel`;
   natively 10 of 10. The chosen latency must keep atime deltas inside 5 to 7 s
   with margin; the controller's latency decides, so the delta is a fixed number
   the test records.
3. **The other guests unchanged.** `idle_long_test_uml` (600 s of virtual time
   in about a minute) and `time_travel_iowait_test` must still pass; compare
   their guest wall time against README's 46 to 62 s. The QEMU and plain UML
   guests do not use the new path and must not change.
4. **A hang looks like a Bazel timeout.** See section 6.

## 6. Steps

Each step is a commit with its test first. The order is what determinism
needs first: measure the leaks, remove them, then the speed work.

0. **Count the interleavings** (small, no repo change). Before anything
   else, count the interleaving states of `sqlite_durability`'s write
   orders and of each stress test's schedules (by reading the tests and, once
   step 4 exists, the dry-run trace). Report each count to russ; any above
   about 100 waits for his decision, and the rest are planned as separate
   targets (step 9).
1. **Read usfstl and settle the unknowns** (about 1 day, no repo change).
   Read `control/` and the vhost-user code of usfstl; write a 100-line
   throwaway controller plus a trivial backend with one disk and boot the
   `uml-scratch/linux-6.18` kernel (`build-6.18`; `uml-scratch` is in
   `lanes/lane-104/`, not the main checkout root) with `time-travel=ext:`
   and `virtio_uml.device=`. Answer: is a START ACK without memfd fatal; the
   handler/ACK ordering; whether `UPDATE` carries the submit time of every
   kick. Risk: the guest hangs on the first wrong message; keep a message
   log in the controller. Output: a note update, not a merged tool.
2. **The determinism test, red** (about 150 lines, small). Boot a guest
   twice on today's kernel with plain `time-travel`; the guest logs its
   clock at each disk completion, and the run compares the two logs and the
   console bytes. Red today (the clocks differ). It also lists the plain
   irqs of a booted guest and the `/dev/urandom` bytes; the output is the
   leak list of section 3a.
3. **The kernel-facts test, red** (about 100 lines, small): a disk write
   with fsync and a timer pending; the delta is below the timer and equal
   across runs. Same kernel.
4. **Controller unit** (about 300 lines C++, plus a fake-guest test): START,
   REQUEST, WAIT, RUN, GET, UPDATE, GET_TOD, a completion list, the
   schedule file's parser and the `shuffle` seed. Pure sockets, no UML.
   Tests first: ordering, a request earlier than a completion, a completion
   earlier than a request, a rule that cannot be honoured.
5. **vhost-user-blk backend** (about 700 lines, medium risk). Tests against
   a fake driver (feature negotiation, a descriptor chain, a flush, two
   requests in flight completed in the schedule's order), then the real
   guest.
6. **Kernel config and the seed patch** (small): `VIRTIO_UML`,
   `VIRTIO_BLK`; and, if step 2 shows the RNG leaking into a verdict, the
   `um_arch.c` patch as a second `patches` entry. `uml_smoke_test` and the
   kernel build are the check.
7. **`uml_runner` and BUILD wiring** (about 150 lines): the controller
   process, the socket path, `time-travel=ext`, `virtio_uml.device`, the
   cleanup, a failure path when the controller exits early, the `schedule`
   and `schedules` macro attributes. Turns steps 2 and 3 green. Switch
   `idle_long_test_uml` and `time_travel_iowait_test` over.
8. **generic/192** on all three file systems, 10 or more uncached runs each,
   with a schedule that sets the latencies (section 5).
9. **Schedule enumeration** (about 200 lines): the dry-run trace, the
   generator and the check that the checked-in set equals the enumeration;
   then the first multi-target test (two requests in flight, both orders).
10. **Optional:** `FREE_UNTIL`, if the guests slow down.

**Step 1 done (2026-12-16, Main's worker; nothing committed but this
paragraph).** A throwaway one-thread controller and vhost-user-blk stub
(366 lines of C++) booted v6.18 UML (this note's base config plus
`UML_TIME_TRAVEL_SUPPORT`, `VIRTIO_UML`, and `RAID6_PQ_BENCHMARK` off,
which time travel depends on) with `time-travel=ext:` and
`virtio_uml.device=SOCK:2`. Guest: a 4096-byte `O_DIRECT` write to
`/dev/vda` while another thread sleeps 10 s. With INBAND, message mode
(memfd version 0): the write took 1,000,448 ns of guest time at a chosen
1 ms latency and 50,000,640 ns at 50 ms, the same in each of 5 runs; the
sleep ended at 10,000,050,944 ns every time; the controller's message log
was byte-identical across runs; 10 s of guest time took about 0.3 s of
wall time. Without INBAND the guest used a kick eventfd and a plain call
irq, the controller saw the kick with a stale time, and the write took
928,922,624, 928,922,624 and 6,128,922,624 ns: neither deterministic nor
the chosen latency. A version-2 memfd (shared memory) gave the same guest
result with no REQUEST, GET or UPDATE messages. Found on the way: socket
paths over 108 bytes fail to bind; the vhost-user header plus a u64 must be
packed; GET_CONFIG is read in 4-byte pieces; the controller must read the
guest's RUN ACK before sending anything else. Not yet explained: the
guest's first clock reading differed between the two latencies (8.9 ms and
1.1 ms after start). The production loop (steps 4, 5 and 7) must add what
the stub left out: several requests in flight and their order from the
schedule, flush and read latencies, VIRTIO_BLK_F_FLUSH and the config
fields, descriptor-chain robustness, SET_MEM_TABLE with several regions,
GET_TOD from the schedule, a non-zero exit on a closed socket, a ready
signal and a log tail for the runner, two devices, and unit tests against a
fake guest and a fake driver. Message mode for step 4: shared memory adds
nothing with one client.

**Step 6 findings (2026-12-16, seed).** Host entropy enters a UML guest
by two paths, both through `os_getrandom` (a host `getrandom()`), the same
in v6.12, v6.18 and v7.3: `setup_arch` in `arch/um/kernel/um_arch.c`
(`os_getrandom` of 32 bytes into `add_bootloader_randomness`, once), and
`arch_get_random_longs` in `arch/um/include/asm/archrandom.h`, which calls
`os_getrandom` on every call; `drivers/char/random.c` calls it from
`extract_entropy` (every CRNG reseed) and `random_init`, so host entropy
keeps entering after boot. `arch_get_random_seed_longs` returns 0. The
rest is a function of guest history under `time-travel=ext`: UML has no
`get_cycles` (generic 0), so `random_get_entropy` falls back to
`ktime_get_mono_fast_ns`, the time-travel clock; interrupt and timer
randomness use that, `jiffies` and the instruction pointer;
`try_to_generate_entropy` the same. `CONFIG_UML_RANDOM` (the host
`/dev/random` driver) selects `HW_RANDOM` and the ARCH=um defconfig sets it
(corrected 2026-12-18: this said no fragment sets it; it fed the host's
randomness to every boot until uml/base.config turned it off). The patch
is `third_party/linux/0002-um-seeded-random.patch`: `um_getrandom()`
replaces `os_getrandom` at both sites and, when the command line has
`dcfs_seed=<hex>` (a `__uml_setup` word), returns a SplitMix64 stream of
the seed (an atomic counter, so any context may call it); without the word
it is the host's `getrandom()` as before. About 60 lines in two files;
applies to v6.12 and v6.18 (v7.3 needs a one-line context fix of the
`#include` hunk). `uml_runner` passes `dcfs_seed=dcf5` for
`time_travel = "ext"` (`uml_seed` overrides; `None` leaves the host's in
and the runner then requires the boots to differ). Measured before the
patch (`time_travel_random_test`, two boots): the UUIDs differ, and
ext4lazyinit's first request came at 4.40, 1.80, 2.60 and 3.80 s of guest
time in four boots.

**Failure modes.** The guest blocks forever if the controller dies: its
`time_travel_handle_message` reads a closed socket and panics with
`time-travel external link is broken`, so a dead controller is a prompt
kernel panic and the runner's console verdict reports it (`panic=-1` in
`KernelCommand` makes the guest exit). The harder case is a controller that
stays alive but stuck, or that never answers a `WAIT`: the guest sits in
`os_poll` with no output, and the only limit is Bazel's, which the README
already says (the runner "has no time limit of its own"); it shows as a
Bazel timeout. To make that readable, the controller should log the last
message it sent and received to a file under the test's outputs, and the
runner should print its tail when the run is killed. A device socket that
drops mid-I/O should fail the controller loudly (non-zero exit), not hang.
The no-timers rule forbids the controller deciding "stuck" by a deadline;
the Bazel limit is the only hang guard, as it is for every guest test now.
Done 2026-12-17: on SIGTERM, uml_time_travel_host writes its last 32
messages and what it waits for to the test log. On a remote executor that
SIGTERM comes only to a target with a termination grace period
(`GUEST_TEST_EXEC_PROPERTIES` in `test/qemu/qemu_test.bzl`, 20 s); with
none, BuildBuddy SIGKILLs the process tree at the deadline and the log is
silent (measured: two probes of a hung guest, without and with it).

A guest that busy-loops also hangs under `ext`: with no wall-clock timer,
guest time does not pass while a CPU spins, so a thread that waits for a
spinning one never wakes (the `setup_time_travel` help in v6.18
`arch/um/kernel/time.c`: inf-cpu "can easily lead to getting stuck (e.g. if
anything in the system busy loops)"). `time_travel_iowait_test_uml`, whose
calibration spins a thread under a 300 ms sleep, hung for 58 minutes under
`ext` (2026-12-17) and stays on basic `time-travel`. A guest test for `ext`
waits only in syscalls that block.

**Performance.** Under `ext` the guest asks the controller on each timer
re-arm and each `GET`: socket round trips of a few microseconds each, many
per virtual millisecond when `FREE_UNTIL` is not sent. The README says
`idle_long_test_uml` uses 600 s of guest clock in 46 to 62 s wall today;
measured 2026-12-17 on one executor, it took 21.0 s of guest wall under
`ext` against 18.5 s under basic `time-travel`. Step 8 (`FREE_UNTIL`) and the
shared memory are the known levers. I/O is synchronous inside the
controller, so a disk-heavy guest (xfstests) runs at host disk speed plus
two socket round trips per request; the vhost-user path copies nothing (the
backend maps the guest memory).

## Open questions

1. Settled by reading source (step 1 confirms on a guest): a START ACK
   without fds is undefined behaviour, and a memfd with a version other
   than 2 falls back cleanly to message mode.
2. Does the handler/ACK order in step 3-4 of section 3 hold with a
   controller that serves `GET` while a completion is pending?
3. What latency per kind is right for generic/192 and for the idle tests?
   A constant per kind is simplest; whether any test wants a latency that
   scales with size is open.
4. Does the four-virtio-devices limit count `virtio_uml` devices, and does
   the rootfs disk move to virtio too (a second device) or stay on `ubd`?
   A guest that keeps `ubd` for the rootfs is not deterministic for its
   I/O: all the guest's disks would have to be virtio.
5. usfstl: does `control/` build alone, and which vhost-user extension
   messages exist? Reuse is optional, not needed.
6. Is Option B worth carrying if the 6.19 or later UML gets SMP? The
   protocol is single-clock either way; not checked.
7. The guest's RNG is seeded from the host in `setup_arch`; is a small patch
   to skip it under `time-travel=ext` acceptable, or must tests keep random
   values out of verdicts?
8. Does the console's write-ready irq fire as a plain event, so that the
   console needs pinning (section 3a)?
9. Which tests are worth enumerating? Two requests in flight are known
   (the 1 GiB race of `time_travel_iowait_test`, `fault_ace`); two guest
   timers cannot be reordered by the controller, so those become test-side
   variants.
