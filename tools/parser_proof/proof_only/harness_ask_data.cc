// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The requests on an open file's data that change nothing of it
// (dcfs/dir_cache_fs_data.cc: Read, Lseek and Fsync, as they are, with IoFd,
// SyncOpenFile, dcfs/open_files.cc and dcfs/periodic_sync.cc's
// MakeCacheDurable), for crux-llvm, over the stubs of the calls on the file, of
// the metadata cache and of the reply (data_stubs.cc). One proof for each, by
// ASK.
//
// Proved, whatever fails, for a file with a row or a removed one, passed
// through or not, open for writing or not:
// - the cache has the row that it had;
// - a read of a file that is not passed through is made once, for what the
//   request says, on a descriptor with the request's O_DIRECT and O_NOATIME;
//   the bytes told are those read;
// - a read of one that is passed through reads nothing: the file is given one
//   hint to read ahead, for what the request says, and the answer is an error,
//   the hint's own or EIO;
// - a seek is answered with what the backing answers to the same one, but on a
//   file open for writing that is not passed through: there all up to the size
//   is data, and a negative offset is the start, if the backing does not refuse
//   it;
// - an fsync is told done only if one of the kind that was asked for succeeded,
//   no earlier write's failure was told, and all that the cache has committed
//   is on the disk; a failed one is kept for the other opens;
// - what an open was owed of earlier failures before an fsync, the fsync tells,
//   also if that open is closed amid it;
// - none looks for the request's interrupt;
// - each errno is told as it is;
// - what an open was told of the failures of its file's writes is kept for that
//   open, after a failed fsync too.
//
// Assumed: an open of access mode 3, for which World has no state, is sent no
// request on data; a read carries the flags of a file open for reading
// (FuseRequestFactsTest.AReadOrWriteCarriesTheFlagsTheFileHasThen); no file is
// larger than an off_t says.
//
// Not covered: that each stub is what its function does (harness_calls.cc
// is the proof of ReadFile and ReadAhead).

#include <fcntl.h>
// SEEK_*: include-cleaner takes the last definition for the one that is used,
// and <stdio.h> repeats them after this.
#include <linux/fs.h>  // NOLINT(misc-include-cleaner): see above

#include <cerrno>
#include <cstddef>
#include <cstdint>

#include "absl/status/status.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/fuse_request.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/data_ghost.h"
#include "tools/parser_proof/data_world.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

// What ASK says.
enum class Asked : uint8_t { kRead, kLseek, kFsync };
constexpr Asked kAsk = Asked::ASK;

absl::Status Ask(DirCacheFS &fs, FuseRequest &request, bool datasync) {
  AssertMayWaitForDisk();
  // Its first call was made: the time of that is not asked for again.
  Request state{.first_backing_call = "first"};
  g_data.offset = static_cast<int64_t>(Any64("offset"));
  g_data.flags = Any32("flags");
  switch (kAsk) {
    case Asked::kRead:
      Assume((g_data.flags & O_ACCMODE) != O_WRONLY);
      g_data.size = Any32("size");
      return fs.Read(state, request, kDataFile,
                     {.fh = kDataHandle,
                      .offset = static_cast<uint64_t>(g_data.offset),
                      .size = static_cast<uint32_t>(g_data.size),
                      .flags = g_data.flags});
    case Asked::kLseek:
      return fs.Lseek(
          state, request, kDataFile,
          {.fh = kDataHandle, .offset = g_data.offset, .whence = g_data.flags});
    case Asked::kFsync:
      return fs.Fsync(state, request, kDataFile,
                      {.fh = kDataHandle, .datasync = datasync});
  }
}

void CheckRead(int told, bool passed_through) {
  Check(g_data.hinted == passed_through, "hint-or-read");
  if (passed_through) {
    Check(!g_data.asked, "read-for-a-hint");
    Check(told == (g_data.error != 0 ? g_data.error : EIO),
          "another-answer-to-a-hint");
    return;
  }
  Check(told == (g_data.asked ? g_data.error : g_data.refused),
        "another-errno");
  if (told == 0) Check(g_data.asked, "done-but-not-asked");
}

void CheckSeek(int told, bool all_data) {
  Check(g_data.error == 0 || told == g_data.error, "another-errno");
  if (g_data.error != 0) return;
  auto whence = static_cast<int>(g_data.flags);
  auto place_told = static_cast<int64_t>(g_data.reply_count);
  if (!all_data) {
    Check(g_data.seeks == 1 && g_data.sought == g_data.offset &&
              g_data.whence == whence,
          "another-seek");
    Check(told == 0 && place_told == g_data.found, "another-place");
    return;
  }
  Check(g_data.sized, "not-by-the-size");
  bool negative = g_data.offset < 0;
  // The backing was asked first, and did not refuse it.
  Check(g_data.seeks == (negative ? 1 : 0), "negative-not-asked");
  if (negative) {
    Check(g_data.sought == g_data.offset && g_data.whence == SEEK_HOLE,
          "another-seek");
  }
  int64_t from = negative ? 0 : g_data.offset;
  if (from >= g_data.file_size) {
    Check(told == ENXIO, "past-the-end");
    return;
  }
  int64_t place = whence == SEEK_DATA ? from : g_data.file_size;
  Check(told == 0 && place_told == place, "a-hole-told");
}

void CheckFsync(int told, bool datasync) {
  Check(g_data.synced_at >= 0, "not-synced");
  Check(g_data.synced_data_alone == datasync, "another-fsync");
  Check(g_data.times_told == 1, "not-asked-what-to-tell");
  if (g_data.sync_error != 0) {
    Check(g_data.failure_kept, "failure-not-kept");
    Check(told == g_data.sync_error, "another-errno-of-the-sync");
    return;
  }
  if (int earlier = g_data.told != 0 ? g_data.told : g_data.owed;
      earlier != 0) {
    Check(told == earlier, "an-earlier-failure-not-told");
    return;
  }
  Check(told == g_data.cache_error, "another-errno-of-the-cache");
  if (told == 0) Check(g_data.cache_durable, "cache-not-durable");
}

void Prove() {
  World world;
  if (kAsk == Asked::kRead) world.ReadsOrWrites();
  DirCacheFS &fs = world.Start(/*two=*/false);
  g_data.byte = static_cast<char>(Any32("byte"));
  g_data.at_end = Either("at-end");
  g_data.file_size = static_cast<int64_t>(Any64("file-size"));
  Assume(g_data.file_size >= 0);
  g_data.cache_durable = Either("cache-durable");
  DataRow before = g_data.row;
  bool datasync = Either("datasync");
  Storage<FuseRequest> request;

  absl::Status answer = Ask(fs, request.value, datasync);

  Check(g_data.replies == 1 || !answer.ok(), "no-reply");
  Check(!g_data.marked && g_data.row.known == before.known &&
            g_data.row.read_at == before.read_at &&
            g_data.row.capability == before.capability,
        "another-row");
  int told = g_data.replies == 0 ? StatusToErrno(answer) : g_data.reply_errno;
  if (kAsk == Asked::kRead) CheckRead(told, world.passed_through());
  if (kAsk == Asked::kLseek) {
    bool by_range = g_data.flags == SEEK_DATA || g_data.flags == SEEK_HOLE;
    CheckSeek(told, by_range && world.written_past_the_backing());
  }
  if (kAsk == Asked::kFsync) CheckFsync(told, datasync);
#ifdef VACUITY_ACCEPT
  if (told == 0) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (told != 0) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
