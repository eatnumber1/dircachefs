// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The device side of vhost-user for one virtio-blk queue, for UML's
// virtio_uml driver, in virtual time (row F1540, step 5): a request
// completes at the controller's time of the kick plus a latency per type.
// The authority for the messages is arch/um/drivers/virtio_uml.c and
// vhost_user.h (Linux v6.18.0). IO is abstract (link, guest memory, image),
// so the unit test needs no UML.
//
// INBAND_NOTIFICATIONS: the guest kicks with VRING_KICK on the main socket;
// the device calls it with SLAVE_VRING_CALL, which carries the timestamp.
#ifndef TEST_QEMU_VHOST_USER_BLK_H_
#define TEST_QEMU_VHOST_USER_BLK_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "test/qemu/request_schedule.h"
#include "test/qemu/request_selector.h"
#include "test/qemu/time_travel_controller.h"

namespace dcfs {

// Takes one line of the request log: its `event`, TT-REQ (completed),
// TT-HELD (held by an `order` rule), TT-CUT (cut the power) or TT-INFLIGHT
// (open at the cut), and the `fields` after it, which the sink puts the
// boot's number between (test/qemu/README.md, "The request log").
using RequestLogSink =
    absl::AnyInvocable<void(std::string_view event, std::string_view fields)>;

// One vhost-user message in either direction: struct vhost_user_header's
// request and flags, the payload after it (the header's size is the
// payload's), and the descriptors that came with it.
struct VhostUserMessage {
  std::uint32_t request = 0;
  std::uint32_t flags = 0;
  std::vector<std::byte> payload;
  std::vector<int> fds;
};

// The device's end of the two sockets. A real one wraps them, and its
// TimeTravelLink::Receive polls the time-travel, vhost-user and
// backend-request sockets together: device messages are handled inside it
// (HandleMessage; HandleBackendReply, which Releases and may send RUN), and
// it keeps polling until a time-travel message arrives, which it returns to
// Run(). Any error from HandleMessage or HandleBackendReply (a failed
// Release, or a reply the guest refused, which is a protocol error) is
// returned from Receive and ends Run().
class VhostUserLink {
 public:
  VhostUserLink() = default;
  VhostUserLink(const VhostUserLink &) = delete;
  VhostUserLink &operator=(const VhostUserLink &) = delete;
  VhostUserLink(VhostUserLink &&) = delete;
  VhostUserLink &operator=(VhostUserLink &&) = delete;
  virtual ~VhostUserLink() = default;

  // A reply on the main socket.
  virtual absl::Status Reply(const VhostUserMessage &message) = 0;
  // A request on the backend-request channel (the fd of SET_SLAVE_REQ_FD).
  virtual absl::Status SendBackendRequest(const VhostUserMessage &message) = 0;
};

// The guest's memory. Map is called for each region of SET_MEM_TABLE with the
// region's descriptor; the real one mmaps it. The returned bytes stay valid
// for the object's life (the device keeps spans into them).
class GuestMemory {
 public:
  GuestMemory() = default;
  GuestMemory(const GuestMemory &) = delete;
  GuestMemory &operator=(const GuestMemory &) = delete;
  GuestMemory(GuestMemory &&) = delete;
  GuestMemory &operator=(GuestMemory &&) = delete;
  virtual ~GuestMemory() = default;

  virtual absl::StatusOr<std::span<std::byte>> Map(int fd, std::uint64_t offset,
                                                   std::uint64_t size) = 0;
};

// The backing image. Offsets are in bytes. A store may hold completed writes
// in a volatile cache, as a disk with a writeback cache does: the virtio
// spec's block device, "Device Requirements: Device Operation"
// (oasis-tcs/virtio-spec device-types/blk/description.tex, read
// 2026-12-17), makes a write stable once
// "a VIRTIO_BLK_T_FLUSH request is sent after the write is completed and is
// completed itself", and before that "the contents of sectors covered by a
// volatile write are undefined in persistent device backend storage".
class BlockStore {
 public:
  BlockStore() = default;
  BlockStore(const BlockStore &) = delete;
  BlockStore &operator=(const BlockStore &) = delete;
  BlockStore(BlockStore &&) = delete;
  BlockStore &operator=(BlockStore &&) = delete;
  virtual ~BlockStore() = default;

  virtual std::uint64_t size_bytes() const = 0;
  // The latest data: a write the store took is read back, stable or not.
  virtual absl::Status Read(std::uint64_t offset, std::span<std::byte> out) = 0;
  // A piece of the data of write `request` (the number the schedule gave
  // it), at `offset`. A request's pieces come one after another, in order.
  virtual absl::Status Write(std::uint64_t request, std::uint64_t offset,
                             std::span<const std::byte> data) = 0;
  // Taken when a FLUSH is submitted: what Flush is to make stable when that
  // FLUSH completes, which is every write taken before now and no later one.
  virtual std::uint64_t FlushPoint() const = 0;
  virtual absl::Status Flush(std::uint64_t point) = 0;
};

// Virtual nanoseconds from a kick to the completion, by request type. A
// request the device cannot parse, or whose type it does not know, completes
// at the kick's own time.
struct VhostUserBlkLatencies {
  std::uint64_t read_ns = 0;
  std::uint64_t write_ns = 0;
  std::uint64_t flush_ns = 0;
  std::uint64_t get_id_ns = 0;
};

// Not thread-safe: the link calls HandleMessage and HandleBackendReply on
// the thread of the controller's Run(), as TimeTravelController's Hold and
// Release require. `link`, `memory`, `store` and `controller` outlive the
// device, which puts completions on `controller` that call back into it.
class VhostUserBlk {
 public:
  // InvalidArgument for a null argument other than `schedule`. A non-null
  // `schedule` (shared by the run's devices, and outliving them) decides the
  // completion order of the requests it has rules for; null: every request
  // completes at its latency. `disk` is this device's number among the
  // run's disks, which a rule's `disk D` names. A non-null `request_log`
  // (outliving the device) gets the lines above; it needs a schedule, which
  // numbers the requests, and is ignored without one.
  static absl::StatusOr<std::unique_ptr<VhostUserBlk>> Create(
      VhostUserLink *link, GuestMemory *memory, BlockStore *store,
      TimeTravelController *controller, VhostUserBlkLatencies latencies,
      RequestSchedule *schedule = nullptr, std::size_t disk = 0,
      RequestLogSink *request_log = nullptr);

  // One message of the guest on the main socket. An error status is a
  // protocol violation (or a failed send); the link then drops the
  // connection, and the guest reports it. A request that fails on the
  // device (an address outside the guest's memory, a failed read) is not an
  // error here: it completes with VIRTIO_BLK_S_IOERR.
  absl::Status HandleMessage(const VhostUserMessage &message);

  // The guest's reply to a SLAVE_VRING_CALL, read from the backend-request
  // channel: it has taken the completion, so the controller may run the
  // guest again (TimeTravelController::Release).
  absl::Status HandleBackendReply(const VhostUserMessage &message);

  // Whether a request the guest kicked has not completed, or a call of the
  // device has no reply yet: the guest closing its sockets now loses I/O.
  bool IoInFlight() const {
    return calls_in_flight_ > 0 || requests_in_flight_ > 0 ||
           controller_->HasPending();
  }

  // The requests the guest kicked that have not completed: for the report of
  // a host that is killed while the guest hangs.
  int RequestsInFlight() const { return requests_in_flight_; }

  // At a power cut (with a schedule): gives the store each write submitted
  // and not completed, in submission order, as if it completed now, so a
  // cut may keep it. Its data is the guest's memory at the cut, one outcome
  // a real device allows; the page may have changed since the submission,
  // as virtio_blk sets no BLK_FEAT_STABLE_WRITES and so
  // mm/page-writeback.c:folio_wait_stable does not wait (Linux v7.3-rc7).
  // A write the device cannot read is left out: it would write nothing.
  // First, one TT-INFLIGHT line to the request log for each request
  // submitted and not completed, in submission order.
  absl::Status TakeWritesInFlight();

  // What the schedule's power cut does (RequestSchedule::CutsAt), run when
  // a kick submits the request it names, before the kick's reply: the host
  // takes every device's writes in flight and shuts the time-travel link
  // (CombinedLink::PowerOff). From then on, as for every device of the
  // run, no request is submitted, and a kick is still answered, so that the
  // guest goes on to that link and dies there. Unset: the cut stops the
  // requests alone.
  void SetPowerCut(absl::AnyInvocable<absl::Status()> power_cut) {
    power_cut_ = std::move(power_cut);
  }

 private:
  struct Region {
    std::uint64_t guest_addr;
    std::uint64_t user_addr;
    std::span<std::byte> bytes;
  };
  // struct vring_desc.
  struct Descriptor {
    std::uint64_t addr;
    std::uint32_t len;
    std::uint16_t flags;
    std::uint16_t next;
  };
  struct Segment {
    std::uint64_t addr;
    std::uint32_t len;
    bool device_writes;
  };
  // A request as parsed at the kick: what its completion will do.
  struct Request {
    std::uint16_t head;
    std::uint32_t type;
    std::uint64_t sector;
    std::vector<Segment> data;
    // The final one-byte descriptor, where the status goes.
    std::optional<Segment> status;
    bool malformed;
    // The number the schedule gave it at the kick; unused with no schedule.
    std::uint64_t index = 0;
    // A FLUSH's BlockStore::FlushPoint, taken at the kick.
    std::uint64_t flush_point = 0;
    // What the request log says of it, set at the kick when there is a log.
    RequestKind kind = RequestKind::kOther;
    std::uint64_t ordinal = 0;
    std::uint64_t submit_ns = 0;
  };
  // A request the log has seen submitted and not completed.
  struct LoggedRequest {
    Request request;
    bool held = false;
  };

  VhostUserBlk(VhostUserLink *link, GuestMemory *memory, BlockStore *store,
               TimeTravelController *controller,
               VhostUserBlkLatencies latencies, RequestSchedule *schedule,
               std::size_t disk, RequestLogSink *request_log);

  // The log line "EVENT <Describe>EXTRA"; nothing with no log.
  void Log(std::string_view event, const Request &request,
           std::string_view extra = "") const;
  // Notes that `request` is submitted and open, held by a rule or not.
  void Track(const Request &request, bool held);
  // "index=N disk=D kind=KIND k=K sector=S bytes=B submit_ns=T1".
  std::string Describe(const Request &request) const;

  // Negotiation and ring setup: vhost_user_blk.cc.
  absl::Status SetFeatures(const VhostUserMessage &message);
  absl::Status SetProtocolFeatures(const VhostUserMessage &message);
  absl::Status SetMemTable(const VhostUserMessage &message);
  absl::Status SetVringNum(const VhostUserMessage &message);
  absl::Status SetVringBase(const VhostUserMessage &message);
  absl::Status GetVringBase(const VhostUserMessage &message);
  absl::Status SetVringAddr(const VhostUserMessage &message);
  absl::Status SetVringEnable(const VhostUserMessage &message);
  absl::Status GetConfig(const VhostUserMessage &message);
  absl::Status Ack(const VhostUserMessage &request, std::uint64_t value);
  absl::Status ReplyWith(const VhostUserMessage &request,
                         std::vector<std::byte> payload);
  // The bytes of [addr, addr + len) if one region holds them all; `user`
  // says whether addr is a frontend (user) address or a guest address.
  std::optional<std::span<std::byte>> Lookup(std::uint64_t addr,
                                             std::uint64_t len,
                                             bool user) const;
  absl::StatusOr<std::span<std::byte>> Translate(std::uint64_t addr,
                                                 std::uint64_t len,
                                                 bool user) const;

  // Requests and their timing: vhost_user_blk_requests.cc.
  absl::Status Kick();
  // The descriptors of the chain at `head`, indirect tables followed; false
  // if the chain loops or leaves the guest's memory.
  bool CollectChain(std::uint16_t head, std::vector<Segment> &chain) const;
  bool CollectIndirect(const Descriptor &table, std::vector<Segment> &chain,
                       std::uint64_t budget) const;
  std::optional<Descriptor> ReadDescriptor(std::uint64_t table, bool user,
                                           std::uint64_t index) const;
  Request ParseChain(std::uint16_t head) const;
  absl::Status Schedule(Request request);
  // Puts the completion of `request` on the controller's calendar at `time`.
  absl::Status ScheduleCompletion(Request request, std::uint64_t time);
  // The completion: does the I/O, fills the used ring, calls the guest.
  absl::Status Complete(const Request &request);
  std::uint8_t Execute(const Request &request, std::uint32_t &written);
  // The guest's buffers of a read or write, if each is in its memory, goes
  // the right way, and all of them fit the image from the request's sector.
  std::optional<std::vector<std::span<std::byte>>> Buffers(
      const Request &request) const;
  std::uint8_t ExecuteReadWrite(const Request &request, std::uint32_t &written);
  std::uint8_t ExecuteGetId(const Request &request, std::uint32_t &written);

  VhostUserLink *link_;
  GuestMemory *memory_;
  BlockStore *store_;
  TimeTravelController *controller_;
  VhostUserBlkLatencies latencies_;
  RequestSchedule *schedule_;
  absl::AnyInvocable<absl::Status()> power_cut_;
  // Whether the run's power was cut (by any device's kick).
  bool PoweredOff() const {
    return schedule_ != nullptr && schedule_->cut_reached();
  }
  std::size_t disk_;
  // Null: no log (also with no schedule, or an empty sink).
  RequestLogSink *request_log_;
  // The requests the log has seen and that have not completed, by number.
  absl::btree_map<std::uint64_t, LoggedRequest> logged_;

  bool backend_request_channel_ = false;
  std::vector<Region> regions_;
  std::uint64_t queue_size_ = 0;
  std::uint64_t desc_addr_ = 0;
  std::uint64_t avail_addr_ = 0;
  std::uint64_t used_addr_ = 0;
  bool vring_addressed_ = false;
  bool vring_enabled_ = false;
  std::uint16_t last_avail_ = 0;
  std::uint16_t used_idx_ = 0;
  // Calls sent whose reply has not come back.
  int calls_in_flight_ = 0;
  // Requests scheduled on the controller whose completion has not run.
  int requests_in_flight_ = 0;
  // The writes among them, by the schedule's number (TakeWritesInFlight).
  absl::btree_map<std::uint64_t, Request> writes_in_flight_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_VHOST_USER_BLK_H_
