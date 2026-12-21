// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/fuse_request.h"

#include <fcntl.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/log_severity.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "dcfs/backing.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/status.h"
#include "dcfs/testonly/wrapper_calls.h"
#include "fuse_lowlevel.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

struct stat MakeStat(ino_t ino, mode_t mode) {
  struct stat st = {};
  st.st_ino = ino;
  st.st_mode = mode;
  return st;
}

EntryReply MakeEntryParam(uint64_t ino, mode_t mode) {
  EntryReply entry = {};
  entry.nodeid = ino;
  entry.attr.st_ino = ino;
  entry.attr.st_mode = mode;
  return entry;
}

// `entry` as libfuse's own struct, for the oracle's size measure.
fuse_entry_param ToLibfuse(const EntryReply &entry) {
  fuse_entry_param param = {};
  param.ino = entry.nodeid;
  param.generation = entry.generation;
  param.attr = entry.attr;
  param.attr_timeout = absl::ToDoubleSeconds(entry.attr_timeout);
  param.entry_timeout = absl::ToDoubleSeconds(entry.entry_timeout);
  return param;
}

TEST(AppendDirEntriesTest, FitsEverythingWhenBufferIsLargeEnough) {
  std::vector<FuseDirEntry> entries = {
      {.name = ".", .stbuf = MakeStat(1, S_IFDIR), .off = 1},
      {.name = "..", .stbuf = MakeStat(1, S_IFDIR), .off = 2},
      {.name = "foo", .stbuf = MakeStat(2, S_IFREG), .off = 3},
  };
  // A size query (null req/buf, as libfuse's fuse_add_direntry allows) for
  // the total space all three entries need.
  size_t total = 0;
  for (const FuseDirEntry &e : entries) {
    total += fuse_add_direntry(
        /*req=*/nullptr, /*buf=*/nullptr, /*bufsize=*/0, e.name.c_str(),
        &e.stbuf, e.off);
  }

  std::vector<char> buf(total);
  size_t used = AppendDirEntries(buf.data(), buf.size(), entries);
  EXPECT_EQ(used, total);
}

TEST(AppendDirEntriesTest, StopsBeforeAnEntryThatDoesNotFit) {
  std::vector<FuseDirEntry> entries = {
      {.name = ".", .stbuf = MakeStat(1, S_IFDIR), .off = 1},
      {.name = "..", .stbuf = MakeStat(1, S_IFDIR), .off = 2},
  };
  size_t first_size =
      fuse_add_direntry(nullptr, nullptr, 0, entries[0].name.c_str(),
                        &entries[0].stbuf, entries[0].off);

  // Room for exactly the first entry, and nothing more.
  std::vector<char> buf(first_size);
  size_t used = AppendDirEntries(buf.data(), buf.size(), entries);
  EXPECT_EQ(used, first_size);
}

TEST(AppendDirEntriesTest, ZeroSizeBufferYieldsNothing) {
  std::vector<FuseDirEntry> entries = {
      {.name = "x", .stbuf = MakeStat(1, S_IFREG), .off = 1},
  };
  EXPECT_EQ(AppendDirEntries(nullptr, 0, entries), 0);
}

TEST(AppendDirEntriesPlusTest, FitsEverythingWhenBufferIsLargeEnough) {
  std::vector<FuseDirEntryPlus> entries = {
      {.name = ".", .entry = MakeEntryParam(1, S_IFDIR), .off = 1},
      {.name = "foo", .entry = MakeEntryParam(2, S_IFREG), .off = 2},
  };
  size_t total = 0;
  for (const FuseDirEntryPlus &e : entries) {
    fuse_entry_param param = ToLibfuse(e.entry);
    total += fuse_add_direntry_plus(nullptr, nullptr, 0, e.name.c_str(), &param,
                                    e.off);
  }

  std::vector<char> buf(total);
  size_t used = AppendDirEntriesPlus(buf.data(), buf.size(), entries);
  EXPECT_EQ(used, total);
}

TEST(AppendDirEntriesPlusTest, StopsBeforeAnEntryThatDoesNotFit) {
  std::vector<FuseDirEntryPlus> entries = {
      {.name = ".", .entry = MakeEntryParam(1, S_IFDIR), .off = 1},
      {.name = "foo", .entry = MakeEntryParam(2, S_IFREG), .off = 2},
  };
  fuse_entry_param first = ToLibfuse(entries[0].entry);
  size_t first_size = fuse_add_direntry_plus(
      nullptr, nullptr, 0, entries[0].name.c_str(), &first, entries[0].off);

  std::vector<char> buf(first_size);
  size_t used = AppendDirEntriesPlus(buf.data(), buf.size(), entries);
  EXPECT_EQ(used, first_size);
}

TEST(StatusToErrnoTest, ErrnoPayloadStatusRoundTrips) {
  absl::Status s = ErrnoToStatus(ENOENT, "open");
  EXPECT_EQ(StatusToErrno(s), ENOENT);
}

TEST(StatusToErrnoTest, PlainCodeStatusUsesFallbackMapping) {
  absl::Status s = absl::PermissionDeniedError("no");
  EXPECT_EQ(StatusToErrno(s), EPERM);
}

// How many times fuse_reply_none was called (the --wrap fake below).
int &RepliesNone() {
  static int replies = 0;
  return replies;
}

// The errno of every fuse_reply_err call (the --wrap fake below).
std::vector<int> &ErrnoReplies() {
  static std::vector<int> replies;
  return replies;
}

// The text of every ERROR logged while it lives.
class ErrorCapture : public absl::LogSink {
 public:
  ErrorCapture() { absl::AddLogSink(this); }
  ErrorCapture(const ErrorCapture &) = delete;
  ErrorCapture &operator=(const ErrorCapture &) = delete;
  ErrorCapture(ErrorCapture &&) = delete;
  ErrorCapture &operator=(ErrorCapture &&) = delete;
  ~ErrorCapture() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    if (entry.log_severity() >= absl::LogSeverity::kError) {
      lines.emplace_back(entry.text_message());
    }
  }
  std::vector<std::string> lines;
};

// FORGET has no reply to carry an error in: a second ReplyNone (a bug) is
// refused, never reaching libfuse with the request it freed, and logged once.
TEST(FuseRequestTest, ReplyNoneTwiceRepliesOnceAndLogsOnce) {
  ErrorCapture errors;
  const int before = RepliesNone();
  {
    FuseRequest req(reinterpret_cast<fuse_req_t>(0x1));
    req.ReplyNone();
    req.ReplyNone();
  }
  EXPECT_EQ(RepliesNone() - before, 1);
  EXPECT_THAT(errors.lines,
              ::testing::ElementsAre(::testing::HasSubstr("already replied")));
}

// The request's credentials go with it: asked after the reply (a bug), the
// question is refused rather than reaching libfuse with the request it
// freed.
TEST(FuseRequestTest, CapFsetidAfterTheReplyIsRefused) {
  FuseRequest req(reinterpret_cast<fuse_req_t>(0x1));
  req.ReplyNone();
  ProcDir proc;
  EXPECT_FALSE(req.CallerHasCapFsetid(proc).ok());
  EXPECT_FALSE(req.CallerHasNamespacedCapFsetidOver(proc, 0, 0).ok());
}

// A request its op did not reply to (a bug) is answered with ECOMM when it
// goes, so that the kernel does not wait for it forever, and logged.
TEST(FuseRequestTest, AnUnrepliedRequestIsAnsweredWithEcommAndLogged) {
  ErrorCapture errors;
  ErrnoReplies().clear();
  {
    FuseRequest req(reinterpret_cast<fuse_req_t>(0x1));
  }
  ASSERT_EQ(ErrnoReplies().size(), 1u);
  EXPECT_EQ(ErrnoToErrorName(ErrnoReplies()[0]), "ECOMM");
  EXPECT_THAT(errors.lines, ::testing::ElementsAre(::testing::HasSubstr(
                                "Replying to FuseRequest in destructor")));
}

// The body of every fuse_reply_buf call (the --wrap fake below).
std::vector<std::string> &BufReplies() {
  static std::vector<std::string> replies;
  return replies;
}

constexpr uint64_t kHandle = 7;
constexpr int32_t kBackingId = 3;

// An open reply is fuse_open_out (fh, open_flags, backing_id) sent as one
// body of fuse_reply_buf, with FOPEN_PASSTHROUGH for a backing id.
TEST(FuseRequestTest, ReplyOpenSendsItsBodyThroughFuseReplyBuf) {
  BufReplies().clear();
  FuseRequest req(reinterpret_cast<fuse_req_t>(0x1));
  OpenReply open{.fh = kHandle, .backing_id = kBackingId};
  ASSERT_TRUE(req.ReplyOpen(open).ok());
  WireBytes<kFuseOpenOutSize> expected = EncodeOpen(open);
  EXPECT_THAT(BufReplies(), ::testing::ElementsAre(std::string(std::string_view(
                                expected.data(), expected.size()))));
  EXPECT_TRUE(req.replied());
}

// Errno 0 is a success with no body (UNLINK, FLUSH, RELEASE, ...), never an
// error reply; any other errno is an error reply with no body.
TEST(FuseRequestTest, ReplyErrnoZeroIsAnEmptySuccessNotAnError) {
  BufReplies().clear();
  ErrnoReplies().clear();
  {
    FuseRequest req(reinterpret_cast<fuse_req_t>(0x1));
    ASSERT_TRUE(req.ReplyErrno(0).ok());
    EXPECT_EQ(req.errno_sent(), 0);
  }
  EXPECT_THAT(BufReplies(), ::testing::ElementsAre(""));
  EXPECT_TRUE(ErrnoReplies().empty());
  {
    FuseRequest req(reinterpret_cast<fuse_req_t>(0x1));
    ASSERT_TRUE(req.ReplyErrno(ENOENT).ok());
  }
  EXPECT_THAT(BufReplies(), ::testing::ElementsAre(""));
  EXPECT_THAT(ErrnoReplies(), ::testing::ElementsAre(ENOENT));
}

// A create reply is the entry then the open part, one body of
// fuse_reply_buf; OpenReply carries a handle and a backing id and no other
// open flag, so neither reply can be asked for one.
TEST(FuseRequestTest, ReplyCreateSendsItsBodyThroughFuseReplyBuf) {
  BufReplies().clear();
  FuseRequest req(reinterpret_cast<fuse_req_t>(0x1));
  EntryReply entry = MakeEntryParam(2, S_IFREG);
  OpenReply open{.fh = kHandle, .backing_id = kBackingId};
  ASSERT_TRUE(req.ReplyCreate(entry, open).ok());
  WireBytes<kFuseCreateOutSize> expected = EncodeCreate(entry, open);
  EXPECT_THAT(BufReplies(), ::testing::ElementsAre(std::string(std::string_view(
                                expected.data(), expected.size()))));
  EXPECT_TRUE(req.replied());
}

}  // namespace
}  // namespace dcfs

// `buf` is const void *, not libfuse's const char *: the linker matches the
// symbol alone.
extern "C" int __wrap_fuse_reply_buf(fuse_req_t, const void *buf, size_t size) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "fuse_reply_buf"){dcfs::WrapperScope::kScenario, ""};
  calls.Fired();
  dcfs::BufReplies().emplace_back(
      buf == nullptr ? "" : static_cast<const char *>(buf), size);
  return 0;
}

extern "C" void __wrap_fuse_reply_none(fuse_req_t) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "fuse_reply_none"){dcfs::WrapperScope::kScenario, ""};
  calls.Fired();
  ++dcfs::RepliesNone();
}

extern "C" int __wrap_fuse_reply_err(fuse_req_t, int err) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "fuse_reply_err"){dcfs::WrapperScope::kScenario, ""};
  calls.Fired();
  dcfs::ErrnoReplies().push_back(err);
  return 0;
}
