// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The golden files are libfuse 3.18.2's encoding of the replies and its
// decoding of the requests (docs/plan/notes/own-fuse-protocol-2026-12-19.md,
// section 4.1). That fuse_wire encodes and decodes as they record is
// fuse_wire_golden_test's. A guest test only because it links libfuse
// (tools/host_tests_kernel_layer.txt); it needs no kernel. And SessionLoop
// answers INIT and DESTROY and runs Destroy as libfuse's session does, for
// every short sequence of them.
// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_join.h"
#include "dcfs/fd.h"
#include "dcfs/fuse_request.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/fuse_wire_golden.h"
#include "dcfs/fuse_wire_request_golden.h"
#include "dcfs/session_loop.h"
#include "dcfs/status.h"
#include "dcfs/termination_signals.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/fuse_wire_cases.h"
#include "dcfs/testonly/fuse_wire_libfuse.h"
#include "fuse_lowlevel.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

TEST(FuseWireDifferentialTest, TheGoldenFileIsLibfusesEncoding) {
  absl::StatusOr<GoldenSet> goldens = ParseGoldens(kFuseWireGoldens);
  ASSERT_THAT(goldens, IsOk());
  absl::StatusOr<GoldenSet> libfuse = LibfuseEncodings();
  ASSERT_THAT(libfuse, IsOk());
  ASSERT_EQ(goldens->size(), libfuse->size())
      << "run //dcfs/testonly:fuse_wire_golden_gen";
  for (size_t i = 0; i < goldens->size(); ++i) {
    SCOPED_TRACE((*goldens)[i].first);
    EXPECT_EQ((*goldens)[i].first, (*libfuse)[i].first);
    EXPECT_EQ(absl::BytesToHexString((*goldens)[i].second),
              absl::BytesToHexString((*libfuse)[i].second));
  }
}

// The decode differential forges a message of every request dcfs serves (a
// type of fuse_wire's RequestBody), so a type fuse_wire gains (flock,
// statx) fails here until a message of it is decoded as libfuse does. Not
// INIT, which the session's own INIT exercises; not INTERRUPT, which
// libfuse hands no op; not the opcodes answered ENOSYS (UnsupportedRequest).
TEST(FuseWireDifferentialTest, TheDifferentialCoversEveryRequestDcfsServes) {
  absl::StatusOr<std::vector<DecodeCase>> cases = LibfuseDecodings();
  ASSERT_THAT(cases, IsOk());
  absl::flat_hash_set<size_t> decoded;
  for (const DecodeCase &c : *cases) {
    absl::StatusOr<DecodedRequest> request =
        DecodeDeviceMessage(std::span(c.message.data(), c.message.size()),
                            SessionState::kInitialized);
    ASSERT_THAT(request, IsOk()) << c.name;
    decoded.insert(request->body.index());
  }
  for (size_t index = 0; index < std::variant_size_v<RequestBody>; ++index) {
    if (index == RequestIndex<InitRequest>() ||
        index == RequestIndex<InterruptRequest>() ||
        index == RequestIndex<UnsupportedRequest>()) {
      continue;
    }
    EXPECT_TRUE(decoded.contains(index))
        << "request type " << index << " of RequestBody has no forged message";
  }
}

// The request golden file is libfuse's decoding: what fuse_wire_golden_test
// holds fuse_wire's to once libfuse leaves.
TEST(FuseWireDifferentialTest, TheRequestGoldenFileIsLibfusesDecoding) {
  absl::StatusOr<std::vector<DecodeCase>> goldens =
      ParseRequestGoldens(kFuseWireRequestGoldens);
  ASSERT_THAT(goldens, IsOk());
  absl::StatusOr<std::vector<DecodeCase>> libfuse = LibfuseDecodings();
  ASSERT_THAT(libfuse, IsOk());
  ASSERT_EQ(goldens->size(), libfuse->size())
      << "run //dcfs/testonly:fuse_wire_golden_gen -- requests";
  for (size_t i = 0; i < goldens->size(); ++i) {
    SCOPED_TRACE((*goldens)[i].name);
    EXPECT_EQ((*goldens)[i].name, (*libfuse)[i].name);
    EXPECT_EQ(absl::BytesToHexString((*goldens)[i].message),
              absl::BytesToHexString((*libfuse)[i].message));
    EXPECT_EQ((*goldens)[i].libfuse, (*libfuse)[i].libfuse);
  }
}

// --- INIT, DESTROY and the session's end ----------------------------------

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

// Where SessionLoop's replies go: beside the INIT replies of its libfuse
// session, in the order written.
class CaptureSink final : public ReplySink {
 public:
  explicit CaptureSink(LifecycleCapture &capture) : capture_(capture) {}
  absl::Status Write(std::span<const struct iovec> parts) override {
    std::string message;
    for (const struct iovec &part : parts) {
      message.append(static_cast<const char *>(part.iov_base), part.iov_len);
    }
    capture_.written.push_back(std::move(message));
    return absl::OkStatus();
  }

 private:
  LifecycleCapture &capture_;
};

// The filesystem of the lifecycle, as libfuse's side has it
// (LibfuseLifecycle): a GETATTR answered ENOENT, its Destroys counted.
class LifecycleHandler final : public RequestHandler {
 public:
  void Serve(const DecodedRequest &request, ReplySink &sink) override {
    EXPECT_THAT(FuseRequest(sink, request).ReplyErrno(ENOENT), IsOk());
  }
  void Destroy() override { ++destroys; }
  int destroys = 0;
};

// SessionLoop's side of LibfuseLifecycle: each message served as read
// (ServeMessage), then the session's end as the daemon's (main.cc): the
// loop's Finish, then libfuse's session goes.
absl::StatusOr<LifecycleOutcome> SessionLoopLifecycle(
    std::span<const LifecycleMessage> sequence) {
  LifecycleCapture capture;
  ASSIGN_OR_RETURN(struct fuse_session * se, InitOnlySession(capture));
  absl::Cleanup end = [se] { fuse_session_destroy(se); };
  NoMessages source;
  uint64_t unique_slot = 0;
  CaptureSink sink(capture);
  LifecycleHandler handler;
  TerminationFlag termination;
  SessionLoop loop(se, source, unique_slot, sink, handler, termination);
  LifecycleOutcome outcome;
  uint64_t unique = 0;
  for (LifecycleMessage message : sequence) {
    unique += kLifecycleUniqueStep;
    ASSIGN_OR_RETURN(std::string request, LifecycleRequest(message, unique));
    size_t before = capture.written.size();
    loop.ServeMessage(request);
    outcome.replies.push_back(
        ReplyErrors(std::span(capture.written).subspan(before)));
  }
  loop.Finish();
  // libfuse's session has no destroy op: SessionLoop's handler is the one.
  outcome.destroys = handler.destroys + capture.destroys;
  return outcome;
}

// Every sequence of the LifecycleMessage kinds of `longest` messages
// or fewer, shortest first and in a fixed order: no sampling.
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

std::string_view NameOf(LifecycleMessage message) {
  if (message == LifecycleMessage::kInit) return "INIT";
  if (message == LifecycleMessage::kRefusedInit) return "INIT(major 6)";
  if (message == LifecycleMessage::kDestroy) return "DESTROY";
  return "OTHER";
}

std::string Spell(std::span<const LifecycleMessage> sequence) {
  return absl::StrJoin(sequence, " ",
                       [](std::string *out, LifecycleMessage message) {
                         out->append(NameOf(message));
                       });
}

// Each message's replies are libfuse's, and Destroy runs when libfuse's
// destroy does, but at most once (docs/plan/notes/own-fuse-protocol-
// 2026-12-19.md, section 2.6, item 6): libfuse runs it again on a DESTROY
// after an INIT that followed a DESTROY. No kernel sends that INIT: one
// per connection (fs/fuse/inode.c:fuse_send_init), whose DESTROY is its
// last message (fuse_conn_destroy aborts it next; Linux v7.3-rc7). An INIT
// of major 6 is refused by both and changes nothing.
TEST(FuseWireDifferentialTest, InitDestroyAndTheEndAreLibfuses) {
  // chosen: four messages reach every state either side keeps (an INIT
  // answered or not, Destroy run or not) and send every message in each.
  constexpr size_t kLongest = 4;
  for (const std::vector<LifecycleMessage> &sequence :
       EverySequence(kLongest)) {
    SCOPED_TRACE(Spell(sequence));
    ASSERT_OK_AND_ASSIGN(LifecycleOutcome libfuse, LibfuseLifecycle(sequence));
    ASSERT_OK_AND_ASSIGN(LifecycleOutcome dcfs, SessionLoopLifecycle(sequence));
    EXPECT_EQ(dcfs.replies, libfuse.replies);
    EXPECT_EQ(dcfs.destroys, std::min(libfuse.destroys, 1));
  }
}

}  // namespace
}  // namespace dcfs
