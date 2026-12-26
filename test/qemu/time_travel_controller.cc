// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/time_travel_controller.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "test/qemu/time_travel_message.h"
#include "test/qemu/time_travel_trace.h"

namespace dcfs {

TimeTravelLink::~TimeTravelLink() = default;
namespace {

// The START ACK's memfd: the header of struct um_timetravel_schedshm, 4096
// bytes (union ... hdr[4096] in um_timetravel.h). All zero, so its version is
// 0 and not UM_TIMETRAVEL_SCHEDSHM_VERSION (2): time_travel_setup_shm
// (arch/um/kernel/time.c, Linux v6.18.0) then falls back to messages. A
// version of 2 would switch the guest to shared memory.
constexpr std::size_t kSharedPageBytes = 4096;

// The client id in the START ACK's time (UM_TIMETRAVEL_START_ACK_ID masks the
// low 16 bits): the one guest is client 0.
constexpr std::uint64_t kClientId = 0;

}  // namespace

absl::StatusOr<std::unique_ptr<TimeTravelController>>
TimeTravelController::Create(std::unique_ptr<TimeTravelLink> link,
                             std::uint64_t time_of_day_ns) {
  if (link == nullptr) return absl::InvalidArgumentError("no link");
  return std::unique_ptr<TimeTravelController>(
      new TimeTravelController(std::move(link), time_of_day_ns));
}

TimeTravelController::TimeTravelController(std::unique_ptr<TimeTravelLink> link,
                                           std::uint64_t time_of_day_ns)
    : link_(std::move(link)), time_of_day_ns_(time_of_day_ns) {}

absl::Status TimeTravelController::Schedule(std::uint64_t time,
                                            Completion completion) {
  if (time < now_) {
    return absl::InvalidArgumentError(
        absl::StrCat("completion at ", time, " ns is before now, ", now_));
  }
  calendar_.emplace(time, std::move(completion));
  return absl::OkStatus();
}

absl::Status TimeTravelController::Run() {
  for (;;) {
    ASSIGN_OR_RETURN(TimeTravelMessage message, link_->Receive());
    trace_.Record(TimeTravelDirection::kGuestToHost, message, now_);
    ++messages_;
    RETURN_IF_ERROR(Handle(message));
    NoteProgress();
  }
}

std::string TimeTravelController::DescribeState() const {
  if (run_ack_seq_.has_value()) {
    return absl::StrCat("waiting for the guest's ACK of RUN seq ",
                        *run_ack_seq_);
  }
  if (waiting_) {
    return absl::StrCat(
        "holding a WAIT (request ",
        request_.has_value() ? absl::StrCat(*request_, " ns") : "?",
        ", holds=", holds_, ")");
  }
  return "waiting for a guest message";
}

absl::Status TimeTravelController::Send(const TimeTravelMessage &message) {
  trace_.Record(TimeTravelDirection::kHostToGuest, message, now_);
  absl::Status sent = link_->Send(message);
  NoteProgress();
  return sent;
}

absl::Status TimeTravelController::Ack(const TimeTravelMessage &message,
                                       std::uint64_t time) {
  return Send({.op = TimeTravelOp::kAck, .seq = message.seq, .time = time});
}

absl::Status TimeTravelController::Handle(const TimeTravelMessage &message) {
  // The guest ACKs a RUN at once (time_travel_handle_message), and nothing
  // else of it is read before.
  if (run_ack_seq_.has_value()) {
    if (message.op != TimeTravelOp::kAck || message.seq != *run_ack_seq_) {
      return absl::InvalidArgumentError(absl::StrCat(
          "expected the ACK of RUN seq ", *run_ack_seq_, ", got op ",
          static_cast<std::uint32_t>(message.op), " seq ", message.seq));
    }
    run_ack_seq_.reset();
    return absl::OkStatus();
  }
  if (message.op == TimeTravelOp::kStart) {
    if (started_) return absl::InvalidArgumentError("START twice");
    started_ = true;
    static constexpr std::array<std::byte, kSharedPageBytes> kPage = {};
    TimeTravelMessage ack = {
        .op = TimeTravelOp::kAck, .seq = message.seq, .time = kClientId};
    trace_.Record(TimeTravelDirection::kHostToGuest, ack, now_);
    return link_->SendStartAck(ack, kPage);
  }
  if (!started_) return absl::InvalidArgumentError("message before START");
  switch (message.op) {
    case TimeTravelOp::kRequest:
      if (message.time < now_) {
        return absl::InvalidArgumentError(absl::StrCat(
            "REQUEST at ", message.time, " ns, before now ", now_));
      }
      request_ = message.time;
      RETURN_IF_ERROR(Ack(message, 0));
      return Advance();
    case TimeTravelOp::kWait:
      // The guest REQUESTs before each WAIT (time_travel_ext_wait); without a
      // request nothing could ever send a RUN, and both sides would block.
      if (!request_.has_value()) {
        return absl::FailedPreconditionError("WAIT with no request");
      }
      waiting_ = true;
      RETURN_IF_ERROR(Ack(message, 0));
      return Advance();
    case TimeTravelOp::kGet:
      return Ack(message, now_);
    case TimeTravelOp::kUpdate:
      if (message.time < now_) {
        return absl::InvalidArgumentError(
            absl::StrCat("UPDATE to ", message.time, " ns, before now ", now_));
      }
      now_ = message.time;
      return Ack(message, 0);
    case TimeTravelOp::kGetTod:
      return Ack(message, time_of_day_ns_);
    case TimeTravelOp::kBroadcast:
      // The guest sends one when a user writes its bc-message file (bc_store
      // in arch/um/kernel/time.c) and waits for the ACK; this controller has
      // no other components to tell.
      return Ack(message, 0);
    default:
      return absl::InvalidArgumentError(
          absl::StrCat("op ", static_cast<std::uint32_t>(message.op),
                       " is not one a guest sends"));
  }
}

absl::Status TimeTravelController::Release() {
  if (holds_ == 0) return absl::FailedPreconditionError("nothing is held");
  --holds_;
  return Advance();
}

absl::Status TimeTravelController::Advance() {
  // While held, the guest is answering a completion: its coming REQUEST may
  // move the next RUN, so nothing is decided until Release().
  while (waiting_ && holds_ == 0 && request_.has_value()) {
    // A completion at the request's time runs first, so the guest wakes
    // to the device's effect.
    if (!calendar_.empty() && calendar_.begin()->first <= *request_) {
      auto due = calendar_.extract(calendar_.begin());
      now_ = std::max(now_, due.key());
      RETURN_IF_ERROR(due.mapped()());
      continue;
    }
    return Grant(*request_);
  }
  return absl::OkStatus();
}

absl::Status TimeTravelController::Grant(std::uint64_t time) {
  now_ = std::max(now_, time);
  std::uint32_t seq = next_seq_++;
  request_.reset();
  waiting_ = false;
  run_ack_seq_ = seq;
  return Send({.op = TimeTravelOp::kRun, .seq = seq, .time = now_});
}

}  // namespace dcfs
