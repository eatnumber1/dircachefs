// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_OUTBOX_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_OUTBOX_H_

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "tools/agents/foreman_journal.h"

namespace dcfs::foreman {

// A message managed by the durable outbox (design note section 3 rule 5).
struct OutboxMessage {
  // The notice kind of formal/foreman.tla (Notices): "complete", "escalation"
  // and so on; it names the message's file.
  std::string id;
  std::string route;
  std::string body;
  // The model's run number: with `id` the notice <<run, id>>.
  int run = 1;
};

// Transport interface for delivering outbox messages.
class DeliveryTransport {
 public:
  DeliveryTransport() = default;
  virtual ~DeliveryTransport() = default;
  DeliveryTransport(const DeliveryTransport &) = default;
  DeliveryTransport &operator=(const DeliveryTransport &) = default;
  DeliveryTransport(DeliveryTransport &&) = default;
  DeliveryTransport &operator=(DeliveryTransport &&) = default;

  // Delivers `message` to its route. Returns OkStatus on receiver
  // acknowledgment, or an error if delivery failed or acknowledgment was not
  // received.
  virtual absl::Status Deliver(const OutboxMessage &message) = 0;
};

// Durable outbox: writes messages atomically to disk (fsync + rename), erases
// only upon acknowledgment, redelivers pending messages upon restart, and sends
// death notices to Main.
class Outbox {
 public:
  // Opens or creates the outbox at `outbox_dir`.
  static absl::StatusOr<Outbox> Open(std::string outbox_dir,
                                     Journal *journal = nullptr);

  // Enqueues a message durably to disk using fsync and rename.
  absl::Status Enqueue(const OutboxMessage &message);

  // Delivers a specific message via `transport`. If acknowledged, erases the
  // message from the outbox and journals the deliver event.
  absl::Status Deliver(const std::string &id, DeliveryTransport &transport);

  // Redelivers all pending messages in the outbox via `transport`.
  // Erases each successfully acknowledged message.
  absl::Status RedeliverAll(DeliveryTransport &transport);

  // Lists all pending message IDs in lexicographical order.
  absl::StatusOr<std::vector<std::string>> ListPending() const;

  // Checks whether a message is still pending in the outbox.
  bool IsPending(const std::string &id) const;

  // Reads a pending message by id.
  absl::StatusOr<OutboxMessage> Read(const std::string &id) const;

  // Sends one death notice to Main when a foreman is dead.
  absl::Status SendDeathNoticeToMain(std::string_view dead_foreman,
                                     DeliveryTransport &transport);

 private:
  explicit Outbox(std::string outbox_dir, Journal *journal)
      : outbox_dir_(std::move(outbox_dir)), journal_(journal) {}

  std::string MessagePath(const std::string &id) const;
  std::string TempPath(const std::string &id) const;

  // Records the run's escalate unless the journal holds it already.
  absl::Status RecordEscalate(int run);

  std::string outbox_dir_;
  Journal *journal_ = nullptr;
};

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_OUTBOX_H_
