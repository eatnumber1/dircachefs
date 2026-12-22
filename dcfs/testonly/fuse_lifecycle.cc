// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/fuse_lifecycle.h"

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <linux/fuse.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "dcfs/fd.h"
#include "dcfs/fuse_init_policy.h"
#include "dcfs/fuse_request.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/session_loop.h"
#include "dcfs/status.h"
#include "dcfs/termination_signals.h"
#include "dcfs/testonly/fuse_wire_cases.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

// `header` of `opcode` on `node` and unique `unique`, then `args`.
std::string Message(uint32_t opcode, uint64_t node, uint64_t unique,
                    std::string_view args) {
  fuse_in_header header = {};
  header.len = static_cast<uint32_t>(sizeof(header) + args.size());
  header.opcode = opcode;
  header.unique = unique;
  header.nodeid = node;
  return absl::StrCat(
      std::string_view(reinterpret_cast<const char *>(&header), sizeof(header)),
      args);
}

template <typename T>
std::string Raw(const T &value) {
  return {reinterpret_cast<const char *>(&value), sizeof(value)};
}

// The lifecycle reads nothing: each message is handed to ServeMessage.
class NoMessages final : public MessageSource {
 public:
  const FileDescriptor &fd() const override { return none_; }
  absl::StatusOr<size_t> Read(std::span<char> /*buffer*/) override {
    ADD_FAILURE() << "the lifecycle read the device";
    return ProducedErrnoToStatus(ENODEV, "no device");
  }

 private:
  FileDescriptor none_;
};

// Where SessionLoop's replies go, in the order written.
class CaptureSink final : public ReplySink {
 public:
  absl::Status Write(std::span<const struct iovec> parts) override {
    std::string message;
    for (const struct iovec &part : parts) {
      message.append(static_cast<const char *>(part.iov_base), part.iov_len);
    }
    written.push_back(std::move(message));
    return absl::OkStatus();
  }
  std::vector<std::string> written;
};

// The filesystem of the lifecycle: any INIT offer accepted, a GETATTR
// answered ENOENT, its Destroys counted.
class LifecycleHandler final : public RequestHandler {
 public:
  void Serve(const DecodedRequest &request, ReplySink &sink) override {
    EXPECT_TRUE(FuseRequest(sink, request).ReplyErrno(ENOENT).ok());
  }
  absl::StatusOr<InitChoice> Init(const InitOffer &offer) override {
    return InitChoice{.grants = InitGrants(offer), .limits = {}};
  }
  void Destroy() override { ++destroys; }
  int destroys = 0;
};

std::string_view NameOf(LifecycleMessage message) {
  if (message == LifecycleMessage::kInit) return "INIT";
  if (message == LifecycleMessage::kRefusedInit) return "INIT(major 6)";
  if (message == LifecycleMessage::kDestroy) return "DESTROY";
  return "OTHER";
}

}  // namespace

absl::StatusOr<std::string> LifecycleRequest(LifecycleMessage message,
                                             uint64_t unique) {
  if (message == LifecycleMessage::kDestroy) {
    return Message(FUSE_DESTROY, 0, unique, "");
  }
  if (message == LifecycleMessage::kOther) {
    return Message(FUSE_GETATTR, FUSE_ROOT_ID, unique, Raw(fuse_getattr_in{}));
  }
  std::vector<InitCase> inits = InitCases();
  if (inits.empty()) return InternalErrorBuilder() << "no INIT case";
  const InitCase &newest = inits.back();
  fuse_init_in in = {};
  in.major = message == LifecycleMessage::kRefusedInit ? FUSE_KERNEL_VERSION - 1
                                                       : FUSE_KERNEL_VERSION;
  in.minor = newest.minor;
  in.max_readahead = newest.max_readahead;
  in.flags = static_cast<uint32_t>(newest.flags);
  // flags2 is the upper half of the 64-bit flags.
  constexpr int kFlags2Shift = 32;
  in.flags2 = static_cast<uint32_t>(newest.flags >> kFlags2Shift);
  return Message(FUSE_INIT, 0, unique, Raw(in));
}

std::vector<int32_t> ReplyErrors(std::span<const std::string> written) {
  std::vector<int32_t> errors;
  errors.reserve(written.size());
  for (const std::string &message : written) {
    fuse_out_header header = {};
    // A message shorter than a header, which neither side writes, has an
    // error no reply carries (an error is 0 or negative).
    if (message.size() < sizeof(header)) {
      constexpr int32_t kNoReplysError = 1;
      errors.push_back(kNoReplysError);
      continue;
    }
    std::memcpy(&header, message.data(), sizeof(header));
    errors.push_back(header.error);
  }
  return errors;
}

std::vector<std::vector<LifecycleMessage>> EverySequence(size_t longest) {
  std::vector<std::vector<LifecycleMessage>> all = {{}};
  size_t begin = 0;
  for (size_t length = 1; length <= longest; ++length) {
    size_t end = all.size();
    for (size_t i = begin; i < end; ++i) {
      for (LifecycleMessage next :
           {LifecycleMessage::kInit, LifecycleMessage::kRefusedInit,
            LifecycleMessage::kDestroy, LifecycleMessage::kOther}) {
        std::vector<LifecycleMessage> longer = all[i];
        longer.push_back(next);
        all.push_back(std::move(longer));
      }
    }
    begin = end;
  }
  return all;
}

absl::StatusOr<LifecycleOutcome> SessionLoopLifecycle(
    std::span<const LifecycleMessage> sequence) {
  NoMessages source;
  uint64_t unique_slot = 0;
  CaptureSink sink;
  LifecycleHandler handler;
  TerminationFlag termination;
  SessionLoop loop(source, unique_slot, sink, handler, termination);
  LifecycleOutcome outcome;
  uint64_t unique = 0;
  for (LifecycleMessage message : sequence) {
    unique += kLifecycleUniqueStep;
    ASSIGN_OR_RETURN(std::string request, LifecycleRequest(message, unique));
    size_t before = sink.written.size();
    loop.ServeMessage(request);
    outcome.replies.push_back(
        ReplyErrors(std::span(sink.written).subspan(before)));
  }
  loop.Finish();
  outcome.destroys = handler.destroys;
  return outcome;
}

std::string LifecycleLine(std::span<const LifecycleMessage> sequence,
                          const LifecycleOutcome &outcome) {
  std::string spelled =
      sequence.empty()
          ? "(no message)"
          : absl::StrJoin(sequence, " ",
                          [](std::string *out, LifecycleMessage message) {
                            out->append(NameOf(message));
                          });
  std::string replies = absl::StrJoin(
      outcome.replies, " | ",
      [](std::string *out, const std::vector<int32_t> &errors) {
        out->append(errors.empty() ? "no reply" : absl::StrJoin(errors, ","));
      });
  if (replies.empty()) replies = "no message";
  return absl::StrCat(spelled, " => ", replies, " => destroys ",
                      outcome.destroys);
}

std::string LifecycleGoldenText(std::span<const LifecycleOutcome> outcomes) {
  std::string text = absl::StrCat(
      "# What a session did with every sequence of INIT, INIT(major 6),\n"
      "# DESTROY and OTHER (a GETATTR) of 0 to ",
      kLifecycleLongest,
      " messages and then\n"
      "# its end, as libfuse 3.18.2 did it (fuse_lifecycle.h): per message\n"
      "# the errors of the replies written, then how many times the\n"
      "# filesystem's destroy ran, at most once. Recorded from libfuse's\n"
      "# own session by //dcfs/testonly:fuse_wire_golden_gen -- lifecycle;\n"
      "# kept when libfuse leaves the build, as the record of its\n"
      "# behaviour that SessionLoop must match. Not a list that only shrinks:\n"
      "# the file is made, never edited.\n"
      "# shrink-only: no\n");
  std::vector<std::vector<LifecycleMessage>> sequences =
      EverySequence(kLifecycleLongest);
  for (size_t i = 0; i < sequences.size() && i < outcomes.size(); ++i) {
    absl::StrAppend(&text, LifecycleLine(sequences[i], outcomes[i]), "\n");
  }
  return text;
}

}  // namespace dcfs
