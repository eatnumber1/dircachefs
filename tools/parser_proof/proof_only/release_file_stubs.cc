// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proof of a release's counts (harness_release_file.cc) needs beside
// open_stubs.cc: the reads of the file and of its row, the last reader's record
// and the row's delete. Each stub is the contract of the function it is linked
// over: any answer that it may give, failures included.
#include <linux/stat.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/nfs_file_ghost.h"
#include "tools/parser_proof/open_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"
#include "tools/parser_proof/release_counts_ghost.h"

namespace dcfs {

ReleaseCounts g_counts;

namespace {

using XattrSet = std::vector<std::pair<std::string, std::string>>;

bool MayBeWritten(const Context &ctx) {
  return ctx.open_for_write->contains(g_open.id);
}

// A statx of the file, which has a mask.
struct statx ReadToRelease() {
  g_counts.stx = ReadTheFile();
  g_counts.read = true;
  g_counts.unlinked = g_counts.stx.stx_nlink == 0 || g_counts.has_no_name;
  return g_counts.stx;
}

// On NFS, DirCacheFS::HasNoName's read before the last open ends: the first one
// of a reader's release, and the second of a last writer's. Nobody is told if
// it fails.
bool ReadsWhetherItHasAName(const Context &ctx) {
  bool of_a_writer = MayBeWritten(ctx) || g_open.writes_ended != 0;
  return g_open.on_nfs && !g_counts.name_looked_up &&
         g_counts.row_reads == (of_a_writer ? 1 : 0);
}

// That read, or the code of its failure.
int NameLookedUp() {
  g_counts.name_looked_up = true;
  if (Either("name-unread")) {
    return static_cast<int>(absl::StatusCode::kInternal);
  }
  if (!g_open.exists) return static_cast<int>(absl::StatusCode::kNotFound);
  g_counts.has_no_name = g_open.links == 0;
  // (Without a read of the file the row stays, though it has none.)
  if (g_counts.read && g_counts.has_no_name) g_counts.unlinked = true;
  return 0;
}

// `failed`, which is kept in `told`.
absl::Status Told(absl::Status failed, uintptr_t &told) {
  told = Inlined(failed);
  return failed;
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// absl::StatusOr<T> as it lies in memory.
struct RawStatx {
  uintptr_t status;
  struct statx value;
};
RawStatx
StatxOfOpen(Context &ctx, Request &, InodeId id, const int &fd) __asm__(
    "_ZN4dcfs15ReadAttrsFromFdERNS_7ContextERNS_7RequestElRKN7bedrock14Fi"
    "leDescriptorE");
RawStatx StatxOfOpen(Context &ctx, Request &, InodeId id, const int &fd) {
  Check(id == g_open.id, "read-inode");
  CheckIsOpen(fd);
  Check(MayBeWritten(ctx), "read-after-the-writes-ended");
  ++g_counts.attrs_asked;
  RawStatx raw = {.status = Inlined(0), .value = {}};
  if (OpenFails("statx-of-open")) {
    raw.status = Inlined(AnyErrno());
    g_counts.unread = raw.status;
  } else {
    raw.value = ReadToRelease();
  }
  return raw;
}

// The attributes of a file with no link are never current (WriteAttrs).
struct RawRow {
  uintptr_t status;
  CachedAttr value;
};
RawRow RowRead(Context &,
               InodeId id) __asm__("_ZN4dcfs7GetAttrERNS_7ContextEl");
RawRow RowRead(Context &ctx, InodeId id) {
  Check(id == g_open.id, "row-inode");
  RawRow raw = {.status = Inlined(0), .value = {}};
  raw.value.st.st_nlink = g_open.links;
  raw.value.backing_ino = kFileIno;
  if (ReadsWhetherItHasAName(ctx)) {
    raw.status = Inlined(NameLookedUp());
    return raw;
  }
  // (dcfs never has the attributes of a file without a name for current.)
  bool unnamed = g_counts.unlinked || (g_open.on_nfs && g_open.links == 0);
  raw.value.valid = !unnamed && Either("valid");
  if (!g_open.exists) {
    raw.status = Inlined(static_cast<int>(absl::StatusCode::kNotFound));
  } else if (OpenFails("get-attr")) {
    // Never NotFound (release_stubs.cc says why).
    raw.status = Inlined(static_cast<int>(absl::StatusCode::kInternal));
    if (g_counts.row_reads == 0) {
      g_counts.row_unread = true;
      g_counts.row_unread_as = raw.status;
    } else {
      // (The delete reads it again, DeleteRemovedRow.)
      g_counts.undeleted = raw.status;
    }
  }
  ++g_counts.row_reads;
  return raw;
}

// What harness_release_record.cc proves of it.
absl::Status FillReleasedAttrs(Context &ctx, Request &, InodeId id,
                               const FileDescriptor &, bool written, bool,
                               absl::FunctionRef<bool()> end_hold,
                               struct statx *absl_nullable fetched) {
  Check(id == g_open.id, "record-inode");
  Check(!MayBeWritten(ctx), "record-while-open-for-writing");
  ++g_counts.records;
  ++g_counts.attrs_asked;
  if (!OpenFails("statx-of-record") && fetched != nullptr) {
    *fetched = ReadToRelease();
  }
  if (!end_hold() || !g_open.exists) return absl::OkStatus();
  if (OpenFails("record")) return Told(AnyErrno(), g_counts.unrecorded);
  // The attributes are unknown if they are not recorded; and a written file's
  // are to be read again, as those of one that was read may be.
  g_open.known = false;
  if (g_counts.read) MayRecordAttrs();
  if (written || Either("access-time-moved")) {
    g_open.store_row = !g_open.mutation_row;
  }
  if (!written) EndTheHold();
  Committed(false);
  return absl::OkStatus();
}

CacheFill BeginFill(const Context &) {
  CacheFill snapshot{.seq = Any64("snapshot")};
  if (!g_counts.xattrs_read) g_counts.snapshot = snapshot.seq;
  g_counts.fill_begun = true;
  return snapshot;
}
std::optional<XattrSet> ReadReleasedXattrs(Context &, Request &, InodeId id,
                                           const FileDescriptor &) {
  Check(id == g_open.id, "xattrs-inode");
  // Else the fill passes over a change that came after the read.
  Check(g_counts.fill_begun, "xattrs-before-the-snapshot");
  ++g_counts.xattrs_asked;
  if (Either("no-xattrs")) return std::nullopt;
  g_counts.xattrs_read = true;
  return XattrSet();
}
absl::StatusOr<bool> FillXattrs(
    Context &ctx, CacheFill snapshot, InodeId id,
    std::span<const std::pair<std::string, std::string>>) {
  Check(id == g_open.id, "xattrs-inode");
  Check(g_counts.xattrs_read, "xattrs-though-unread");
  Check(snapshot.seq == g_counts.snapshot, "xattrs-by-another-snapshot");
  // (MayRecordCapability.)
  Check(MayBeWritten(ctx), "xattrs-after-the-writes-ended");
  ++g_counts.fills;
  if (OpenFails("fill-xattrs")) {
    return Told(AnyErrno(), g_counts.xattrs_unrecorded);
  }
  return Either("filled");
}

// The row goes, and with it its hold's (ON DELETE CASCADE).
absl::Status DeleteInode(Context &, InodeId id,
                         absl::FunctionRef<void()> deleted) {
  Check(id == g_open.id, "delete-inode");
  Check(g_counts.read && g_counts.unlinked, "deleted-without-a-look");
  Check(g_open.links_there == 0, "deleted-with-a-link");
  if (OpenFails("delete")) {
    return Told({absl::StatusCode::kInternal, ""}, g_counts.undeleted);
  }
  g_counts.deleted = true;
  DropRows();
  deleted();
  Committed(false);
  return absl::OkStatus();
}

absl::Status UnheardWriteError(Context &, Request &, const FileDescriptor &) {
  if (Either("unheard")) return AnyErrno();
  return absl::OkStatus();
}
void NoteWriteError(Context &, InodeId id, int) {
  Check(id == g_open.id, "write-error-inode");
  // Nobody is left to be told.
  Check(g_counts.errors_ended == 0, "error-noted-after-the-last-open");
}
void EndWriteErrors(Context &, InodeId id) {
  Check(id == g_open.id, "write-error-inode");
  ++g_counts.errors_ended;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
