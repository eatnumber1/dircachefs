// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether a listing moves its directory's access time
// (dcfs/dir_cache_fs_lookup.cc: StampListing, as it is), for crux-llvm, over
// the stubs of the table of the opens and of the stamp
// (stamp_listing_stubs.cc).
//
// Proved, for any flags and any handle, of an open directory or of none:
// - with O_NOATIME nothing is stamped, and the open stays as it is;
// - else the directory itself is stamped, once;
// - once a read for that open has failed, the stamp may read nothing of the
//   source; before, it reads until one fails, and then the open notes it.
//
// Not covered: the stamp itself (StampAtime; formal/atime_matrix.tla), that
// each reply asks for it with the request's flags (harness_listing.cc), and
// that the kernel sends the flags that the descriptor has
// (listing_atime_test).

#include <fcntl.h>

#include <cstdint>

#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/open_files.h"
#include "dcfs/reply_attr.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/stamp_listing_ghost.h"

namespace dcfs {

// Private members of DirCacheFS: an explicit instantiation may name them
// ([temp.spec.general]).
// NOLINTBEGIN(misc-use-internal-linkage): the friend is found by the tag, which
// must not be local to have it declared here and defined by the instantiation.
template <typename Tag, auto kMember>
struct Expose {
  friend constexpr auto MemberOf(Tag) { return kMember; }
};
struct StampListingTag {};
constexpr auto MemberOf(StampListingTag);
template struct Expose<StampListingTag, &DirCacheFS::StampListing>;
struct NoReadsTag {};
constexpr auto MemberOf(NoReadsTag);
template struct Expose<NoReadsTag, DirCacheFS::SourceReads::kNone>;
struct UntilOneFailsTag {};
constexpr auto MemberOf(UntilOneFailsTag);
template struct Expose<UntilOneFailsTag,
                       DirCacheFS::SourceReads::kUntilOneFails>;
// NOLINTEND(misc-use-internal-linkage)

namespace {

// A DirCacheFS that nobody constructs: of its members StampListing has only
// the table of the opens, which is a stub.
union Storage {
  Storage() : none() {}
  Storage(const Storage &) = delete;
  Storage &operator=(const Storage &) = delete;
  Storage(Storage &&) = delete;
  Storage &operator=(Storage &&) = delete;
  ~Storage() {}
  char none;
  DirCacheFS value;
};

void Prove() {
  AssertMayWaitForDisk();
  Storage storage;
  DirCacheFS &fs = *Cleared(storage.value);
  Request request;
  OpenDirectory open;
  bool read_failed = Either("read-failed");
  bool stamp_failed = Either("stamp-failed");
  open.read_failed = read_failed;
  open.stamp_failed = stamp_failed;
  bool is_open = Either("open");
  auto dir = static_cast<InodeId>(Any64("dir"));
  uint32_t flags = Any32("flags");
  g_stamp.request = &request;
  g_stamp.dir = dir;
  g_stamp.handle = Any64("handle");
  g_stamp.open = is_open ? &open : nullptr;
  g_stamp.source_reads_it = Either("source-reads-it");

  (fs.*MemberOf(StampListingTag()))(request, dir, g_stamp.handle, flags);

  bool quiet = (flags & O_NOATIME) != 0;
  Check(g_stamp.stamps == (quiet ? 0 : 1), "stamps");
  bool failed_before = read_failed || stamp_failed;
  if (!quiet && is_open) {
    Check(g_stamp.reads == static_cast<int>(failed_before
                                                ? MemberOf(NoReadsTag())
                                                : MemberOf(UntilOneFailsTag())),
          "reads");
  }
  bool fails_now = !quiet && is_open && !g_stamp.source_reads_it;
  Check(open.stamp_failed == (stamp_failed || fails_now), "failure-noted");
  Check(open.read_failed == read_failed, "another-failure-noted");
#ifdef VACUITY_ACCEPT
  if (!quiet && is_open && failed_before) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (quiet) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
