// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The requests that change an open file's data (dcfs/dir_cache_fs_data.cc:
// Write, Fallocate and CopyFileRange, as they are, with IoFd, OpenToWrite,
// AttrChangePhase3, SyncIfAsked, SyncOpenFile and dcfs/open_files.cc), for
// crux-llvm, over the stubs of the metadata cache, of the calls on the file and
// of the reply (data_stubs.cc). One proof for each, by CHANGE; a copy has two,
// by TWO_FILES.
//
// Proved, whatever fails, for a file with a row or a removed one, passed
// through or not:
// - the call is made once at most, as the caller, for what the request says,
//   whether it was interrupted or not (nothing looks); before it, phase 1 has
//   marked the attributes and the capability unknown; it is given the Mutation
//   of the file, a removed one's too, which has not ended;
// - where the filesystem ends a copy at a signal, a copy may be two calls: the
//   second is for what the first left, and is made only after a whole piece and
//   with no signal; a failure of it is not told;
// - at each commit, and at the end, the cache takes no attributes for current,
//   and no capability, that were read before the call, one that failed or was
//   cut short too;
// - the reply says the count that the call told; its errno, or that of the
//   first step before the call that failed, is the answer; no failure of phase
//   3 is told;
// - an fallocate or a copy of some bytes, on an open with O_SYNC or O_DSYNC, is
//   told done only if an fsync that began after it succeeded (with O_SYNC one
//   of the metadata too), and no earlier write's failure was told; a failed
//   one is kept for the other opens;
// - a descriptor to write that was opened for the request is closed before the
//   reply; and none is opened for an fallocate where a close is told the
//   writers' errors;
// - no copy is asked for to a descriptor with O_APPEND, and one to a file made
//   append-only since its open is left to the kernel.
//
// Assumed: a write carries the flags of a file open for writing
// (FuseRequestFactsTest.AReadOrWriteCarriesTheFlagsTheFileHasThen), the
// kernel's writeback none (fs/fuse/file.c:fuse_write_args_fill, Linux v6.18);
// an open of access mode 3, which is a writer without a descriptor to write
// (ReopenToWrite), and for which World has no state, is sent no change; a copy
// of some bytes ended, in both files, where a file may end (CopyFileRangeFd in
// data_stubs.cc). Of what a copy asks for, nothing is assumed.
//
// Not covered: a write's own sync, for which the kernel sends an FSYNC
// (FuseRequestFactsTest.ASyncWriteIsFollowedByAnFsyncBeforeItReturns); real
// concurrency (a stub says only that another change overlapped); that the row
// of a file open for writing stays unknown (harness_refresh_attrs.cc); a copy
// between two handles of one file; that each stub is what its function does.

#include <fcntl.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>

#include "absl/status/status.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_request.h"
#include "dcfs/interrupts.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/data_ghost.h"
#include "tools/parser_proof/data_world.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

// What CHANGE says.
enum class Change : uint8_t { kWrite, kFallocate, kCopy };
constexpr Change kChange = Change::CHANGE;

#ifdef TWO_FILES
constexpr bool kTwoFiles = true;
#else
constexpr bool kTwoFiles = false;
#endif

constexpr std::array<char, 1> kBytes = {};

// A signal to the caller may be there at the first look between two pieces of a
// copy, and is there at the second. So three pieces or more are not proved:
// each is asked for as the second is.
class Signals final : public Interrupts {
 public:
  bool Interrupted() override {
    ++looks_;
    if (looks_ == 1 && !Either("signal")) return false;
    g_data.copy_goes_on = false;
    return true;
  }

 private:
  int looks_ = 0;
};

absl::Status Ask(DirCacheFS &fs, FuseRequest &request) {
  AssertMayWaitForDisk();
  Signals signals;
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  state.interrupts = &signals;
  g_data.offset = static_cast<int64_t>(Any64("offset"));
  g_data.flags = Any32("flags");
  if (kChange == Change::kWrite) {
    g_data.size = kBytes.size();
    g_data.data = kBytes.data();
    g_data.writeback = Either("writeback");
    Assume(g_data.writeback ? g_data.flags == 0
                            : (g_data.flags & O_ACCMODE) != O_RDONLY);
    return fs.Write(state, request, kDataFile,
                    {.fh = kDataHandle,
                     .offset = static_cast<uint64_t>(g_data.offset),
                     .data = kBytes,
                     .flags = g_data.flags,
                     .cache = g_data.writeback});
  }
  g_data.size = Any64("size");
  if (kChange == Change::kFallocate) {
    return fs.Fallocate(state, request, kDataFile,
                        {.fh = kDataHandle,
                         .offset = static_cast<uint64_t>(g_data.offset),
                         .length = g_data.size,
                         .mode = g_data.flags});
  }
  g_data.other_offset = static_cast<int64_t>(Any64("other-offset"));
  return fs.CopyFileRange(state, request, kTwoFiles ? kOtherFile : kDataFile,
                          {.fh_in = kTwoFiles ? kOtherHandle : kDataHandle,
                           .off_in = g_data.other_offset,
                           .nodeid_out = kDataFile,
                           .fh_out = kDataHandle,
                           .off_out = g_data.offset,
                           .length = g_data.size,
                           .flags = g_data.flags});
}

// The errno told, or 0.
int ToldTo(const absl::Status &answer) {
  return g_data.replies == 0 ? StatusToErrno(answer) : g_data.reply_errno;
}

// Before the call.
void CheckRefusal(int told) {
  Check(told != 0, "done-but-not-asked");
  if (!g_data.fds.append_only) {
    Check(told == g_data.refused, "another-errno-of-a-refusal");
  }
  if (kChange == Change::kCopy && g_data.fds.append_only) {
    Check(told == EOPNOTSUPP, "append-only-not-left-to-the-kernel");
  }
}

// `sync_flags`: those of the opens.
void CheckAnswer(int told, int sync_flags) {
  if (!g_data.asked) {
    CheckRefusal(told);
    return;
  }
  if (g_data.error != 0) {
    Check(told == g_data.error, "another-errno");
    Check(g_data.synced_at < 0, "synced-a-failure");
    return;
  }
  Check(!g_data.copy_goes_on, "ended-early");
  bool syncs = kChange != Change::kWrite && sync_flags != 0 &&
               (kChange != Change::kCopy || g_data.count != 0);
  Check(syncs == (g_data.synced_at >= 0), "synced");
  Check(g_data.times_told == (syncs ? 1 : 0), "not-asked-what-to-tell");
  if (g_data.sync_error != 0) {
    Check(told == g_data.sync_error, "another-errno-of-the-sync");
    return;
  }
  if (syncs && g_data.told != 0) {
    Check(told == g_data.told, "an-earlier-failure-not-told");
    return;
  }
  Check(told == 0, "done-but-an-error");
  if (syncs) {
    Check(g_data.synced_at == g_data.changes, "synced-before-the-change");
    Check(g_data.synced_data_alone == (sync_flags == O_DSYNC), "another-fsync");
  }
  if (kChange != Change::kFallocate) {
    Check(g_data.reply_count == g_data.count, "count");
  }
}

void Prove() {
  World world;
  if (kChange == Change::kWrite) world.ReadsOrWrites();
  if (kChange == Change::kCopy) world.MayCopyInPieces();
  DirCacheFS &fs = world.Start(kTwoFiles);
  Storage<FuseRequest> request;

  absl::Status answer = Ask(fs, request.value);

  Check(g_data.replies == 1 || !answer.ok(), "no-reply");
  if (kChange != Change::kWrite) {
    Check(!g_data.replied_in_flight, "reply-with-the-mutation-in-flight");
  }
  CheckTheRowIsTrue();
  Check(!IsOpen(kPlainFd) && !IsOpen(kAppendFd), "descriptor-left-open");
  if (kChange == Change::kFallocate && world.closes_tell()) {
    Check(g_data.fds.reopens == 0, "opened-beside-a-writer");
  }
  if (g_data.sync_error != 0) Check(g_data.failure_kept, "failure-not-kept");
  CheckAnswer(ToldTo(answer), world.sync_flags());
#ifdef VACUITY_ACCEPT
  if (answer.ok() && !g_data.removed && g_data.changes > 0) {
    Check(false, "vacuity-accept");
  }
#endif
#ifdef VACUITY_REFUSE
  if (g_data.replies == 0 && g_data.error != 0 && g_data.changes > 0) {
    Check(false, "vacuity-refuse");
  }
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
