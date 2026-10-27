// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_outbox.h"

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs::foreman {

absl::StatusOr<Outbox> Outbox::Open(std::string outbox_dir, Journal *journal) {
  return Outbox(std::move(outbox_dir), journal);
}

absl::Status Outbox::Enqueue(const OutboxMessage &message) {
  return absl::UnimplementedError("outbox not implemented yet");
}

absl::Status Outbox::Deliver(const std::string &id, DeliveryTransport &transport) {
  return absl::UnimplementedError("outbox not implemented yet");
}

absl::Status Outbox::RedeliverAll(DeliveryTransport &transport) {
  return absl::UnimplementedError("outbox not implemented yet");
}

absl::StatusOr<std::vector<std::string>> Outbox::ListPending() const {
  return absl::UnimplementedError("outbox not implemented yet");
}

bool Outbox::IsPending(const std::string &id) const {
  return false;
}

absl::StatusOr<OutboxMessage> Outbox::Read(const std::string &id) const {
  return absl::UnimplementedError("outbox not implemented yet");
}

absl::Status Outbox::SendDeathNoticeToMain(std::string_view dead_foreman,
                                          DeliveryTransport &transport) {
  return absl::UnimplementedError("outbox not implemented yet");
}

}  // namespace dcfs::foreman
