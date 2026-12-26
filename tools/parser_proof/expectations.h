// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The expectation of a decoded request: the table's row of each opcode and what
// each field must hold of the message's bytes. `check(condition, tag)` is the
// caller's: a disproof for the crux-llvm harnesses, a test failure for
// expectations_test (every build, the proofs' skipped ones too). Each request
// is bound whole: a field added to it fails the build here. This is the one
// text of what each field must hold, for the proofs and the native test alike:
// a field named wrongly the same way here and in the decoder passes both, and
// only the guests' real messages would show it. Whoever adds an opcode writes
// its CheckOp from the UAPI struct, not from fuse_wire.cc, and has it read.
#ifndef TOOLS_PARSER_PROOF_EXPECTATIONS_H_
#define TOOLS_PARSER_PROOF_EXPECTATIONS_H_

#include <linux/fuse.h>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>
#include <variant>

#include "absl/base/nullability.h"
#include "bedrock/span_of.h"
#include "fusewire/fuse_wire.h"
#include "tools/fuse_extract/decoder_reference.h"
#include "tools/parser_proof/row_shapes.h"

namespace dcfs {

constexpr size_t kHeader = sizeof(fuse_in_header);

// An opcode as a type, to pick the function that checks its request.
template <uint32_t op>
struct OpTag {};

constexpr int kFlags2Shift = 32;  // fuse_init_in::flags2 is the upper word
// Where `flags` lies in the 8 bytes of a SETXATTR's compat struct: after size.
constexpr size_t kSetxattrFlagsAt = sizeof(uint32_t);

// Every field of each UAPI struct dcfs reads, named once: a field added to one
// breaks the build here (its binding has one name too few), and each field no
// request holds is named `dropped_` with the reason beside it. A field that
// only some ops drop (a flag word's other bits; RELEASEDIR's lock_owner, which
// goes with FUSE_FLOCK_LOCKS) is read by the others and named plain.
template <typename... T>
void Used(const T &...) {}

inline void NameEveryField(const fuse_init_in &fields) {
  const auto &[major, minor, max_readahead, flags, flags2, dropped_unused] =
      fields;  // dropped_unused: reserved, zero from the kernel
  Used(major, minor, max_readahead, flags, flags2, dropped_unused);
  Used(fields.unused);  // by name: a renamed field breaks the build
}
inline void NameEveryField(const fuse_forget_in &fields) {
  const auto &[nlookup] = fields;
  Used(nlookup);
}
inline void NameEveryField(const fuse_batch_forget_in &fields) {
  const auto &[count, dropped_dummy] = fields;  // dropped_dummy: padding
  Used(count, dropped_dummy);
  Used(fields.dummy);
}
inline void NameEveryField(const fuse_interrupt_in &fields) {
  const auto &[unique] = fields;
  Used(unique);
}
inline void NameEveryField(const fuse_getattr_in &fields) {
  const auto &[getattr_flags, dropped_dummy, fh] = fields;  // dummy: padding
  Used(getattr_flags, dropped_dummy, fh);
  Used(fields.dummy);
}
// dropped_lock_owner: whose locks a truncate meets; dcfs keeps none
// (FUSE_POSIX_LOCKS is not granted). The paddings and unused are unused.
inline void NameEveryField(const fuse_setattr_in &fields) {
  const auto &[valid, dropped_padding, fh, size, dropped_lock_owner, atime,
               mtime, ctime, atimensec, mtimensec, ctimensec, mode,
               dropped_unused4, uid, gid, dropped_unused5] = fields;
  Used(valid, dropped_padding, fh, size, dropped_lock_owner, atime, mtime,
       ctime, atimensec, mtimensec, ctimensec, mode, dropped_unused4, uid, gid,
       dropped_unused5);
  Used(fields.padding, fields.lock_owner, fields.unused4, fields.unused5);
}
inline void NameEveryField(const fuse_access_in &fields) {
  const auto &[mask, dropped_padding] = fields;  // padding
  Used(mask, dropped_padding);
  Used(fields.padding);
}
inline void NameEveryField(const fuse_mknod_in &fields) {
  const auto &[mode, rdev, umask, dropped_padding] = fields;  // padding
  Used(mode, rdev, umask, dropped_padding);
  Used(fields.padding);
}
inline void NameEveryField(const fuse_mkdir_in &fields) {
  const auto &[mode, umask] = fields;
  Used(mode, umask);
}
inline void NameEveryField(const fuse_rename_in &fields) {
  const auto &[newdir] = fields;
  Used(newdir);
}
inline void NameEveryField(const fuse_rename2_in &fields) {
  const auto &[newdir, flags, dropped_padding] = fields;  // padding
  Used(newdir, flags, dropped_padding);
  Used(fields.padding);
}
inline void NameEveryField(const fuse_link_in &fields) {
  const auto &[oldnodeid] = fields;
  Used(oldnodeid);
}
// dropped_open_flags: the file is new, so nothing is truncated.
inline void NameEveryField(const fuse_create_in &fields) {
  const auto &[flags, mode, umask, dropped_open_flags] = fields;
  Used(flags, mode, umask, dropped_open_flags);
  Used(fields.open_flags);
}
// dropped_open_flags: FUSE_OPEN_KILL_SUIDGID, set only with O_TRUNC, which
// FUSE_ATOMIC_O_TRUNC (not granted) lets through.
inline void NameEveryField(const fuse_open_in &fields) {
  const auto &[flags, dropped_open_flags] = fields;
  Used(flags, dropped_open_flags);
  Used(fields.open_flags);
}
// dropped_read_flags: its one flag says lock_owner is set; dropped_lock_owner:
// dcfs keeps no locks (FUSE_POSIX_LOCKS is not granted). Of READDIR and
// READDIRPLUS `flags` is dropped too: a directory's open flags change no
// reading of it, dcfs has them from OPENDIR (READ reads it).
inline void NameEveryField(const fuse_read_in &fields) {
  const auto &[fh, offset, size, dropped_read_flags, dropped_lock_owner, flags,
               dropped_padding] = fields;
  Used(fh, offset, size, dropped_read_flags, dropped_lock_owner, flags,
       dropped_padding);
  Used(fields.read_flags, fields.lock_owner, fields.padding);
}
// Of RELEASEDIR `release_flags` and `lock_owner` are dropped: the one the
// kernel sets is of an flock(2) the server keeps (FUSE_FLOCK_LOCKS is not
// granted), and lock_owner is that flock's owner. RELEASE reads both.
inline void NameEveryField(const fuse_release_in &fields) {
  const auto &[fh, flags, release_flags, lock_owner] = fields;
  Used(fh, flags, release_flags, lock_owner);
}
inline void NameEveryField(const fuse_fsync_in &fields) {
  const auto &[fh, fsync_flags, dropped_padding] = fields;  // padding
  Used(fh, fsync_flags, dropped_padding);
  Used(fields.padding);
}
inline void NameEveryField(const fuse_flush_in &fields) {
  const auto &[fh, dropped_unused, dropped_padding, lock_owner] = fields;
  Used(fh, dropped_unused, dropped_padding, lock_owner);
  Used(fields.unused, fields.padding);
}
// dropped_lock_owner: dcfs keeps no locks (FUSE_POSIX_LOCKS is not granted).
inline void NameEveryField(const fuse_write_in &fields) {
  const auto &[fh, offset, size, write_flags, dropped_lock_owner, flags,
               dropped_padding] = fields;
  Used(fh, offset, size, write_flags, dropped_lock_owner, flags,
       dropped_padding);
  Used(fields.lock_owner, fields.padding);
}
inline void NameEveryField(const fuse_ioctl_in &fields) {
  const auto &[fh, flags, cmd, arg, in_size, out_size] = fields;
  Used(fh, flags, cmd, arg, in_size, out_size);
}
inline void NameEveryField(const fuse_fallocate_in &fields) {
  const auto &[fh, offset, length, mode, dropped_padding] = fields;  // padding
  Used(fh, offset, length, mode, dropped_padding);
  Used(fields.padding);
}
inline void NameEveryField(const fuse_lseek_in &fields) {
  const auto &[fh, offset, whence, dropped_padding] = fields;  // padding
  Used(fh, offset, whence, dropped_padding);
  Used(fields.padding);
}
inline void NameEveryField(const fuse_copy_file_range_in &fields) {
  const auto &[fh_in, off_in, nodeid_out, fh_out, off_out, len, flags] = fields;
  Used(fh_in, off_in, nodeid_out, fh_out, off_out, len, flags);
}
inline void NameEveryField(const fuse_getxattr_in &fields) {
  const auto &[size, dropped_padding] = fields;  // padding
  Used(size, dropped_padding);
  Used(fields.padding);
}

// The bytes of `bytes` at `offset` as a T. A UAPI struct is read whole, with
// every field named above.
template <typename T>
T At(std::span<const char> bytes, size_t offset) {
  T value = Load<T>(bytes.subspan(offset));
  if constexpr (requires { NameEveryField(value); }) {
    NameEveryField(value);
  }
  return value;
}

// The address of bytes[offset].
inline const void *absl_nonnull Where(std::span<const char> bytes,
                                      size_t offset) {
  return bytes.subspan(offset).data();
}

// The decoded header against the message's: every field of it.
template <typename Checker>
void CheckHeaderWith(Checker check, const RequestHeader &decoded,
                     std::span<const char> message) {
  auto header = Load<fuse_in_header>(message);
  Used(header.padding);  // by name: a renamed field breaks the build
  const auto &[opcode, unique, nodeid, uid, gid, pid] = decoded;
  check(opcode == header.opcode, "header.opcode");
  check(unique == header.unique, "header.unique");
  check(nodeid == header.nodeid, "header.nodeid");
  check(uid == header.uid, "header.uid");
  check(gid == header.gid, "header.gid");
  check(pid == header.pid, "header.pid");
}

// The shapes the proofs take, each one for its opcode: the table's, with the
// struct sizes of the UAPI (and of the compat prefix of SETXATTR, which dcfs
// asks for: it grants no FUSE_SETXATTR_EXT).
static_assert(kFuseWriteShapes == 2);
static_assert(kFuseWriteShape1[0].size == sizeof(fuse_write_in));
static_assert(kFuseSetxattrShapes == 2);
static_assert(kFuseSetxattrShape1[0].size == FUSE_COMPAT_SETXATTR_IN_SIZE);
static_assert(kFuseInitShapes == 1);
static_assert(kFuseDestroyShapes == 1);
static_assert(kFuseForgetShapes == 1);
static_assert(kFuseBatchForgetShapes == 1);
static_assert(kFuseBatchForgetShape0.size() == 2 &&
              kFuseBatchForgetShape0[0].size == sizeof(fuse_batch_forget_in) &&
              kFuseBatchForgetShape0[1].kind == RowItemKind::kPayload &&
              kFuseBatchForgetShape0[1].size == sizeof(fuse_forget_one) &&
              kFuseBatchForgetShape0[1].count_at ==
                  offsetof(fuse_batch_forget_in, count));
static_assert(kFuseInterruptShapes == 1);
static_assert(kFuseInterruptShape0.size() == 1 &&
              kFuseInterruptShape0[0].size == sizeof(fuse_interrupt_in));
static_assert(kFuseGetattrShapes == 1);
static_assert(kFuseSetattrShapes == 1);
static_assert(kFuseReadlinkShapes == 1);
static_assert(kFuseStatfsShapes == 1);
static_assert(kFuseAccessShapes == 1);
static_assert(kFuseLookupShapes == 1);
static_assert(kFuseUnlinkShapes == 1);
static_assert(kFuseRmdirShapes == 1);
static_assert(kFuseRemovexattrShapes == 1);
static_assert(kFuseSymlinkShapes == 1);
static_assert(kFuseMknodShapes == 1);
static_assert(kFuseMkdirShapes == 1);
static_assert(kFuseRenameShapes == 1);
static_assert(kFuseRename2Shapes == 1);
static_assert(kFuseLinkShapes == 1);
static_assert(kFuseCreateShapes == 1);
static_assert(kFuseTmpfileShapes == 1);
static_assert(kFuseOpenShapes == 1);
static_assert(kFuseOpendirShapes == 1);
static_assert(kFuseReadShapes == 1);
static_assert(kFuseReaddirShapes == 1);
static_assert(kFuseReaddirplusShapes == 1);
static_assert(kFuseReleaseShapes == 1 && kFuseReleasedirShapes == 1);
static_assert(kFuseReleaseShape0.size() == 1 &&
              kFuseReleaseShape0[0].size == sizeof(fuse_release_in));
static_assert(kFuseReleasedirShape0.size() == 1 &&
              kFuseReleasedirShape0[0].size == sizeof(fuse_release_in));
static_assert(kFuseFsyncShapes == 1);
static_assert(kFuseFsyncdirShapes == 1);
static_assert(kFuseFlushShapes == 1);
static_assert(kFuseIoctlShapes == 2);
static_assert(kFuseIoctlShape0.size() == 1 && kFuseIoctlShape1.size() == 2 &&
              kFuseIoctlShape0[0].kind == kFuseIoctlShape1[0].kind &&
              kFuseIoctlShape0[0].size == kFuseIoctlShape1[0].size &&
              kFuseIoctlShape1[1].kind == RowItemKind::kPayload);
static_assert(kFuseFallocateShapes == 1);
static_assert(kFuseLseekShapes == 1);
static_assert(kFuseCopyFileRangeShapes == 1);
static_assert(kFuseCopyFileRange64Shapes == 1);
static_assert(kFuseGetxattrShapes == 1);
static_assert(kFuseListxattrShapes == 1);

// The table's shape of opcode `op`. Where the kernels send two, dcfs asks for
// one: WRITE's struct is 40 bytes, SETXATTR's the 8 of the compat prefix (dcfs
// grants no FUSE_SETXATTR_EXT), IOCTL's carries the payload its `in_size`
// counts (the struct alone is that, for 0); the other is refused wherever it
// is not also a message of that one.
constexpr std::span<const RowItem> Row(uint32_t op) {
  switch (op) {
    case FUSE_WRITE:
      return kFuseWriteShape1;
    case FUSE_SETXATTR:
      return kFuseSetxattrShape1;
    case FUSE_INIT:
      return kFuseInitShape0;
    case FUSE_DESTROY:
      return kFuseDestroyShape0;
    case FUSE_FORGET:
      return kFuseForgetShape0;
    case FUSE_BATCH_FORGET:
      return kFuseBatchForgetShape0;
    case FUSE_INTERRUPT:
      return kFuseInterruptShape0;
    case FUSE_GETATTR:
      return kFuseGetattrShape0;
    case FUSE_SETATTR:
      return kFuseSetattrShape0;
    case FUSE_READLINK:
      return kFuseReadlinkShape0;
    case FUSE_STATFS:
      return kFuseStatfsShape0;
    case FUSE_ACCESS:
      return kFuseAccessShape0;
    case FUSE_LOOKUP:
      return kFuseLookupShape0;
    case FUSE_UNLINK:
      return kFuseUnlinkShape0;
    case FUSE_RMDIR:
      return kFuseRmdirShape0;
    case FUSE_REMOVEXATTR:
      return kFuseRemovexattrShape0;
    case FUSE_SYMLINK:
      return kFuseSymlinkShape0;
    case FUSE_MKNOD:
      return kFuseMknodShape0;
    case FUSE_MKDIR:
      return kFuseMkdirShape0;
    case FUSE_RENAME:
      return kFuseRenameShape0;
    case FUSE_RENAME2:
      return kFuseRename2Shape0;
    case FUSE_LINK:
      return kFuseLinkShape0;
    case FUSE_CREATE:
      return kFuseCreateShape0;
    case FUSE_TMPFILE:
      return kFuseTmpfileShape0;
    case FUSE_OPEN:
      return kFuseOpenShape0;
    case FUSE_OPENDIR:
      return kFuseOpendirShape0;
    case FUSE_READ:
      return kFuseReadShape0;
    case FUSE_READDIR:
      return kFuseReaddirShape0;
    case FUSE_READDIRPLUS:
      return kFuseReaddirplusShape0;
    case FUSE_FSYNC:
      return kFuseFsyncShape0;
    case FUSE_FSYNCDIR:
      return kFuseFsyncdirShape0;
    case FUSE_FLUSH:
      return kFuseFlushShape0;
    case FUSE_IOCTL:
      return kFuseIoctlShape1;
    case FUSE_FALLOCATE:
      return kFuseFallocateShape0;
    case FUSE_LSEEK:
      return kFuseLseekShape0;
    case FUSE_COPY_FILE_RANGE:
      return kFuseCopyFileRangeShape0;
    case FUSE_COPY_FILE_RANGE_64:
      return kFuseCopyFileRange64Shape0;
    case FUSE_GETXATTR:
      return kFuseGetxattrShape0;
    case FUSE_LISTXATTR:
      return kFuseListxattrShape0;
    case FUSE_RELEASE:
      return kFuseReleaseShape0;
    case FUSE_RELEASEDIR:
      return kFuseReleasedirShape0;
    default:
      return {};
  }
}

// The name of a part of the request that is a view into the message.
template <typename Checker>
void CheckName(Checker check, std::string_view name, std::span<const char> args,
               const RowPart &part, std::string_view what) {
  check(name.data() == Where(args, part.offset), what);
  check(name.size() == part.size, what);
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_INIT>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<InitRequest>(&body);
  check(r != nullptr, "type");
  const auto &[offer] = *r;
  const auto &[major, minor, max_readahead, flags] = offer;
  auto in = At<fuse_init_in>(args, layout[0].offset);
  uint64_t joined = in.flags;
  if ((in.flags & FUSE_INIT_EXT) != 0) {
    joined |= static_cast<uint64_t>(in.flags2) << kFlags2Shift;
  }
  check(major == in.major, "major");
  check(minor == in.minor, "minor");
  check(max_readahead == in.max_readahead, "max_readahead");
  check(flags == joined, "flags");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_DESTROY>, const RequestBody &body,
             std::span<const char>, const RowLayout &) {
  static_assert(std::is_empty_v<DestroyRequest>);
  check(std::holds_alternative<DestroyRequest>(body), "type");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_FORGET>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<ForgetRequest>(&body);
  check(r != nullptr, "type");
  const auto &[nlookup] = *r;
  check(nlookup == At<fuse_forget_in>(args, layout[0].offset).nlookup,
        "nlookup");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_BATCH_FORGET>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<BatchForgetRequest>(&body);
  check(r != nullptr, "type");
  const auto &[forgets] = *r;
  check(
      forgets.size() == At<fuse_batch_forget_in>(args, layout[0].offset).count,
      "count");
  check(forgets.size() * sizeof(fuse_forget_one) == layout[1].size, "count");
  for (size_t i = 0; i < forgets.size(); ++i) {
    const auto &[nodeid, nlookup] = forgets[i];
    size_t at = layout[1].offset + (i * sizeof(fuse_forget_one));
    check(nodeid == At<uint64_t>(args, at), "nodeid");
    check(nlookup == At<uint64_t>(args, at + sizeof(uint64_t)), "nlookup");
  }
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_INTERRUPT>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<InterruptRequest>(&body);
  check(r != nullptr, "type");
  const auto &[target] = *r;
  check(target == At<fuse_interrupt_in>(args, layout[0].offset).unique,
        "target");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_GETATTR>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<GetattrRequest>(&body);
  check(r != nullptr, "type");
  const auto &[fh] = *r;
  auto in = At<fuse_getattr_in>(args, layout[0].offset);
  check(fh.has_value() == ((in.getattr_flags & FUSE_GETATTR_FH) != 0),
        "fh present");
  if (fh.has_value()) check(*fh == in.fh, "fh");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_SETATTR>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  // The valid bits the request names one by one, and the two it does not
  // ask a change by (FATTR_FH is the handle, FATTR_LOCKOWNER is dropped).
  constexpr uint32_t kNamed = FATTR_MODE | FATTR_UID | FATTR_GID | FATTR_SIZE |
                              FATTR_ATIME | FATTR_MTIME | FATTR_ATIME_NOW |
                              FATTR_MTIME_NOW | FATTR_CTIME |
                              FATTR_KILL_SUIDGID;
  constexpr uint32_t kNoChange = FATTR_FH | FATTR_LOCKOWNER;
  const auto *r = std::get_if<SetattrRequest>(&body);
  check(r != nullptr, "type");
  const auto &[changes, fh, mode, uid, gid, size, atime, atimensec, mtime,
               mtimensec, ctime, ctimensec] = *r;
  const auto &[c_mode, c_uid, c_gid, c_size, c_atime, c_mtime, c_atime_now,
               c_mtime_now, c_ctime, c_kill_suidgid, c_unnamed_bits] = changes;
  auto in = At<fuse_setattr_in>(args, layout[0].offset);
  check(c_mode == ((in.valid & FATTR_MODE) != 0), "changes.mode");
  check(c_uid == ((in.valid & FATTR_UID) != 0), "changes.uid");
  check(c_gid == ((in.valid & FATTR_GID) != 0), "changes.gid");
  check(c_size == ((in.valid & FATTR_SIZE) != 0), "changes.size");
  check(c_atime == ((in.valid & FATTR_ATIME) != 0), "changes.atime");
  check(c_mtime == ((in.valid & FATTR_MTIME) != 0), "changes.mtime");
  check(c_atime_now == ((in.valid & FATTR_ATIME_NOW) != 0),
        "changes.atime_now");
  check(c_mtime_now == ((in.valid & FATTR_MTIME_NOW) != 0),
        "changes.mtime_now");
  check(c_ctime == ((in.valid & FATTR_CTIME) != 0), "changes.ctime");
  check(c_kill_suidgid == ((in.valid & FATTR_KILL_SUIDGID) != 0),
        "changes.kill_suidgid");
  check(c_unnamed_bits == ((in.valid & ~(kNamed | kNoChange)) != 0),
        "changes.unnamed_bits");
  check(fh.has_value() == ((in.valid & FATTR_FH) != 0), "fh present");
  if (fh.has_value()) check(*fh == in.fh, "fh");
  check(mode == in.mode, "mode");
  check(uid == in.uid, "uid");
  check(gid == in.gid, "gid");
  check(size == in.size, "size");
  check(atime == in.atime, "atime");
  check(atimensec == in.atimensec, "atimensec");
  check(mtime == in.mtime, "mtime");
  check(mtimensec == in.mtimensec, "mtimensec");
  check(ctime == in.ctime, "ctime");
  check(ctimensec == in.ctimensec, "ctimensec");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_READLINK>, const RequestBody &body,
             std::span<const char>, const RowLayout &) {
  static_assert(std::is_empty_v<ReadlinkRequest>);
  check(std::holds_alternative<ReadlinkRequest>(body), "type");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_STATFS>, const RequestBody &body,
             std::span<const char>, const RowLayout &) {
  static_assert(std::is_empty_v<StatfsRequest>);
  check(std::holds_alternative<StatfsRequest>(body), "type");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_ACCESS>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<AccessRequest>(&body);
  check(r != nullptr, "type");
  const auto &[mask] = *r;
  check(mask == At<fuse_access_in>(args, layout[0].offset).mask, "mask");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_LOOKUP>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<LookupRequest>(&body);
  check(r != nullptr, "type");
  const auto &[name] = *r;
  CheckName(check, name, args, layout[0], "name");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_UNLINK>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<UnlinkRequest>(&body);
  check(r != nullptr, "type");
  const auto &[name] = *r;
  CheckName(check, name, args, layout[0], "name");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_RMDIR>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<RmdirRequest>(&body);
  check(r != nullptr, "type");
  const auto &[name] = *r;
  CheckName(check, name, args, layout[0], "name");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_REMOVEXATTR>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<RemovexattrRequest>(&body);
  check(r != nullptr, "type");
  const auto &[name] = *r;
  CheckName(check, name, args, layout[0], "name");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_SYMLINK>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<SymlinkRequest>(&body);
  check(r != nullptr, "type");
  const auto &[name, target] = *r;
  CheckName(check, name, args, layout[0], "name");
  CheckName(check, target, args, layout[1], "target");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_MKNOD>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<MknodRequest>(&body);
  check(r != nullptr, "type");
  const auto &[name, mode, rdev, umask] = *r;
  auto in = At<fuse_mknod_in>(args, layout[0].offset);
  check(mode == in.mode, "mode");
  check(rdev == in.rdev, "rdev");
  check(umask == in.umask, "umask");
  CheckName(check, name, args, layout[1], "name");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_MKDIR>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<MkdirRequest>(&body);
  check(r != nullptr, "type");
  const auto &[name, mode, umask] = *r;
  auto in = At<fuse_mkdir_in>(args, layout[0].offset);
  check(mode == in.mode, "mode");
  check(umask == in.umask, "umask");
  CheckName(check, name, args, layout[1], "name");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_RENAME>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<RenameRequest>(&body);
  check(r != nullptr, "type");
  const auto &[newdir, flags, oldname, newname] = *r;
  check(newdir == At<fuse_rename_in>(args, layout[0].offset).newdir, "newdir");
  check(flags == 0, "flags");
  CheckName(check, oldname, args, layout[1], "oldname");
  CheckName(check, newname, args, layout[2], "newname");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_RENAME2>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<RenameRequest>(&body);
  check(r != nullptr, "type");
  const auto &[newdir, flags, oldname, newname] = *r;
  auto in = At<fuse_rename2_in>(args, layout[0].offset);
  check(newdir == in.newdir, "newdir");
  check(flags == in.flags, "flags");
  CheckName(check, oldname, args, layout[1], "oldname");
  CheckName(check, newname, args, layout[2], "newname");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_LINK>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<LinkRequest>(&body);
  check(r != nullptr, "type");
  const auto &[oldnodeid, newname] = *r;
  check(oldnodeid == At<fuse_link_in>(args, layout[0].offset).oldnodeid,
        "oldnodeid");
  CheckName(check, newname, args, layout[1], "newname");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_CREATE>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<CreateRequest>(&body);
  check(r != nullptr, "type");
  const auto &[name, flags, mode, umask] = *r;
  auto in = At<fuse_create_in>(args, layout[0].offset);
  check(flags == in.flags, "flags");
  check(mode == in.mode, "mode");
  check(umask == in.umask, "umask");
  CheckName(check, name, args, layout[1], "name");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_TMPFILE>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  // The name the kernel sends too means nothing for a file with no name.
  const auto *r = std::get_if<TmpfileRequest>(&body);
  check(r != nullptr, "type");
  const auto &[flags, mode, umask] = *r;
  auto in = At<fuse_create_in>(args, layout[0].offset);
  check(flags == in.flags, "flags");
  check(mode == in.mode, "mode");
  check(umask == in.umask, "umask");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_OPEN>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<OpenRequest>(&body);
  check(r != nullptr, "type");
  const auto &[flags] = *r;
  check(flags == At<fuse_open_in>(args, layout[0].offset).flags, "flags");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_OPENDIR>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<OpendirRequest>(&body);
  check(r != nullptr, "type");
  const auto &[flags] = *r;
  check(flags == At<fuse_open_in>(args, layout[0].offset).flags, "flags");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_READ>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<ReadRequest>(&body);
  check(r != nullptr, "type");
  const auto &[fh, offset, size, flags] = *r;
  auto in = At<fuse_read_in>(args, layout[0].offset);
  check(fh == in.fh, "fh");
  check(offset == in.offset, "offset");
  check(size == in.size, "size");
  check(flags == in.flags, "flags");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_READDIR>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<ReaddirRequest>(&body);
  check(r != nullptr, "type");
  const auto &[fh, offset, size] = *r;
  auto in = At<fuse_read_in>(args, layout[0].offset);
  check(fh == in.fh, "fh");
  check(offset == in.offset, "offset");
  check(size == in.size, "size");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_READDIRPLUS>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<ReaddirplusRequest>(&body);
  check(r != nullptr, "type");
  const auto &[fh, offset, size] = *r;
  auto in = At<fuse_read_in>(args, layout[0].offset);
  check(fh == in.fh, "fh");
  check(offset == in.offset, "offset");
  check(size == in.size, "size");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_RELEASE>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<ReleaseRequest>(&body);
  check(r != nullptr, "type");
  const auto &[fh, flags, flush, flock_unlock, lock_owner] = *r;
  auto in = At<fuse_release_in>(args, layout[0].offset);
  check(fh == in.fh, "fh");
  check(flags == in.flags, "flags");
  check(flush == ((in.release_flags & FUSE_RELEASE_FLUSH) != 0), "flush");
  check(flock_unlock == ((in.release_flags & FUSE_RELEASE_FLOCK_UNLOCK) != 0),
        "flock_unlock");
  check(lock_owner == in.lock_owner, "lock_owner");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_RELEASEDIR>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<ReleasedirRequest>(&body);
  check(r != nullptr, "type");
  const auto &[fh, flags] = *r;
  auto in = At<fuse_release_in>(args, layout[0].offset);
  check(fh == in.fh, "fh");
  check(flags == in.flags, "flags");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_FSYNC>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<FsyncRequest>(&body);
  check(r != nullptr, "type");
  const auto &[fh, datasync] = *r;
  auto in = At<fuse_fsync_in>(args, layout[0].offset);
  check(fh == in.fh, "fh");
  check(datasync == ((in.fsync_flags & FUSE_FSYNC_FDATASYNC) != 0), "datasync");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_FSYNCDIR>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<FsyncdirRequest>(&body);
  check(r != nullptr, "type");
  const auto &[fh, datasync] = *r;
  auto in = At<fuse_fsync_in>(args, layout[0].offset);
  check(fh == in.fh, "fh");
  check(datasync == ((in.fsync_flags & FUSE_FSYNC_FDATASYNC) != 0), "datasync");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_FLUSH>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<FlushRequest>(&body);
  check(r != nullptr, "type");
  const auto &[fh, lock_owner] = *r;
  auto in = At<fuse_flush_in>(args, layout[0].offset);
  check(fh == in.fh, "fh");
  check(lock_owner == in.lock_owner, "lock_owner");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_WRITE>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<WriteRequest>(&body);
  check(r != nullptr, "type");
  const auto &[fh, offset, data, flags, cache] = *r;
  auto in = At<fuse_write_in>(args, layout[0].offset);
  check(fh == in.fh, "fh");
  check(offset == in.offset, "offset");
  check(flags == in.flags, "flags");
  check(cache == ((in.write_flags & FUSE_WRITE_CACHE) != 0), "cache");
  check(data.data() == Where(args, layout[1].offset), "data");
  check(data.size() == layout[1].size, "data");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_IOCTL>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<FuseIoctlRequest>(&body);
  check(r != nullptr, "type");
  const auto &[fh, flags, cmd, arg, in_bytes, out_size] = *r;
  auto in = At<fuse_ioctl_in>(args, layout[0].offset);
  check(fh == in.fh, "fh");
  check(flags == in.flags, "flags");
  check(cmd == in.cmd, "cmd");
  check(arg == in.arg, "arg");
  check(out_size == in.out_size, "out_size");
  check(in_bytes.data() == Where(args, layout[1].offset), "in");
  check(in_bytes.size() == layout[1].size, "in");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_FALLOCATE>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<FallocateRequest>(&body);
  check(r != nullptr, "type");
  const auto &[fh, offset, length, mode] = *r;
  auto in = At<fuse_fallocate_in>(args, layout[0].offset);
  check(fh == in.fh, "fh");
  check(offset == in.offset, "offset");
  check(length == in.length, "length");
  check(mode == in.mode, "mode");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_LSEEK>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<LseekRequest>(&body);
  check(r != nullptr, "type");
  const auto &[fh, offset, whence] = *r;
  auto in = At<fuse_lseek_in>(args, layout[0].offset);
  check(fh == in.fh, "fh");
  check(std::bit_cast<uint64_t>(offset) == std::bit_cast<uint64_t>(in.offset),
        "offset");
  check(whence == in.whence, "whence");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_GETXATTR>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<GetxattrRequest>(&body);
  check(r != nullptr, "type");
  const auto &[name, size] = *r;
  check(size == At<fuse_getxattr_in>(args, layout[0].offset).size, "size");
  CheckName(check, name, args, layout[1], "name");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_LISTXATTR>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<ListxattrRequest>(&body);
  check(r != nullptr, "type");
  const auto &[size] = *r;
  check(size == At<fuse_getxattr_in>(args, layout[0].offset).size, "size");
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_SETXATTR>, const RequestBody &body,
             std::span<const char> args, const RowLayout &layout) {
  const auto *r = std::get_if<SetxattrRequest>(&body);
  check(r != nullptr, "type");
  const auto &[name, value, flags] = *r;
  check(flags == At<uint32_t>(args, layout[0].offset + kSetxattrFlagsAt),
        "flags");
  CheckName(check, name, args, layout[1], "name");
  check(value.data() == Where(args, layout[2].offset), "value");
  check(value.size() == layout[2].size, "value");
}

// COPY_FILE_RANGE's length is clamped in the narrow form, and the wide form
// (COPY_FILE_RANGE_64) is the length as it is.
template <typename Checker>
void CheckCopy(Checker check, bool wide, const RequestBody &body,
               std::span<const char> args, const RowLayout &layout) {
  // The narrow form's length is clamped to a page short of 4 GiB.
  constexpr uint64_t kClampOfANarrowCopy = 0xfffff000;
  const auto *r = std::get_if<CopyFileRangeRequest>(&body);
  check(r != nullptr, "type");
  const auto &[fh_in, off_in, nodeid_out, fh_out, off_out, length, flags,
               width] = *r;
  auto in = At<fuse_copy_file_range_in>(args, layout[0].offset);
  check(fh_in == in.fh_in, "fh_in");
  check(std::bit_cast<uint64_t>(off_in) == std::bit_cast<uint64_t>(in.off_in),
        "off_in");
  check(nodeid_out == in.nodeid_out, "nodeid_out");
  check(fh_out == in.fh_out, "fh_out");
  check(std::bit_cast<uint64_t>(off_out) == std::bit_cast<uint64_t>(in.off_out),
        "off_out");
  check(flags == in.flags, "flags");
  if (!wide) {
    check(
        length == (in.len < kClampOfANarrowCopy ? in.len : kClampOfANarrowCopy),
        "length");
    check(width == CopyWidth::kNarrow, "width");
  } else {
    check(length == in.len, "length");
    check(width == CopyWidth::kWide, "width");
  }
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_COPY_FILE_RANGE>,
             const RequestBody &body, std::span<const char> args,
             const RowLayout &layout) {
  CheckCopy(check, false, body, args, layout);
}

template <typename Checker>
void CheckOp(Checker check, OpTag<FUSE_COPY_FILE_RANGE_64>,
             const RequestBody &body, std::span<const char> args,
             const RowLayout &layout) {
  CheckCopy(check, true, body, args, layout);
}

// The decoded request of opcode `op` against the bytes of the arguments at the
// parts the row placed. An opcode with a row and no CheckOp above does not
// compile: it would compare nothing.
template <uint32_t op, typename Checker>
void CheckFields(Checker check, const RequestBody &body,
                 std::span<const char> args, const RowLayout &layout) {
  CheckOp(check, OpTag<op>{}, body, args, layout);
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_EXPECTATIONS_H_
