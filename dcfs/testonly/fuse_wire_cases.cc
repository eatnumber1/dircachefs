// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/fuse_wire_cases.h"

#include <linux/fuse.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/functional/overload.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "dcfs/fuse_init_policy.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/status.h"
#include "dcfs/testonly/fuse_init_offers.h"

namespace dcfs {
namespace {

// chosen: distinct values for the fields of each reply, so that a field
// written to the wrong place shows.
constexpr uint64_t kNode = 7;
constexpr uint64_t kGeneration = 28;
constexpr uint64_t kFh = 11;
constexpr int32_t kBackingId = 31;
constexpr uint32_t kSize = 4096;
constexpr uint64_t kLarge = uint64_t{1} << 40;
constexpr uint32_t kMode = 0640;
constexpr int64_t kTime = 1700000000;
constexpr uint32_t kNanoseconds = 999999999;
constexpr int64_t kWholeSeconds = 5;
constexpr int64_t kSecondAndAHalfMs = 1500;
// The largest device numbers the wire's 32-bit rdev carries the kernel's
// way: a 12-bit major and a 20-bit minor (include/linux/kdev_t.h:
// new_encode_dev, Linux v7.3-rc7).
constexpr uint32_t kLargestMajor = (1u << 12) - 1;
constexpr uint32_t kLargestMinor = (1u << 20) - 1;
// NAME_MAX: the longest name a dirent carries.
constexpr size_t kNameMax = 255;
// An errno beyond the kernel's [1, 511] (fs/fuse/dev.c:fuse_dev_do_write,
// Linux v7.3-rc7), which both encoders send as ERANGE.
constexpr int kBeyondTheKernelsErrors = 600;
// What DirCacheFS::Init asks for as max_backing_stack_depth over a backing
// file system that is not stacked: libfuse's FUSE_BACKING_STACKED_OVER, 1
// (include/fuse_common.h, libfuse 3.18.2; dcfs/dir_cache_fs.cc,
// DirCacheFS::Init).
constexpr uint32_t kBackingStackDepth = 1;
// The page size of the hosts and guests the goldens are made and checked
// on, which libfuse's max_write counts in (getpagesize()).
constexpr uint32_t kPageSize = 4096;
// The offset of fuse_init_out::minor in an INIT reply: after
// fuse_out_header and fuse_init_out::major.
constexpr size_t kInitMinorOffset = sizeof(fuse_out_header) + sizeof(uint32_t);

struct stat SomeStat() {
  // chosen: an inode number that needs all 64 bits.
  constexpr ino_t kIno = 0x1122334455667788;
  struct stat st = {};
  st.st_ino = kIno;
  st.st_mode = S_IFREG | kMode;
  st.st_nlink = 2;
  // chosen: unlike every other field, st_blksize's kSize included.
  constexpr uid_t kOwnerUid = 2000;
  st.st_uid = kOwnerUid;
  st.st_gid = kMode;
  st.st_rdev = makedev(kLargestMajor, kLargestMinor);
  st.st_size = static_cast<off_t>(kLarge);
  st.st_blksize = kSize;
  // chosen: unlike an entry's generation (kGeneration).
  constexpr blkcnt_t kBlocks = 24;
  st.st_blocks = kBlocks;
  st.st_atim = {.tv_sec = -1, .tv_nsec = 1};
  st.st_mtim = {.tv_sec = kTime, .tv_nsec = 2};
  st.st_ctim = {.tv_sec = kTime + 1, .tv_nsec = kNanoseconds};
  return st;
}

EntryCase SomeEntry(absl::Duration entry_timeout, absl::Duration attr_timeout) {
  return {.nodeid = kNode,
          .generation = kGeneration,
          .attr = SomeStat(),
          .entry_timeout = entry_timeout,
          .attr_timeout = attr_timeout};
}

EntryReply ToEntryReply(const EntryCase &entry) {
  return {.nodeid = entry.nodeid,
          .generation = entry.generation,
          .attr = entry.attr,
          .entry_timeout = entry.entry_timeout,
          .attr_timeout = entry.attr_timeout};
}

OpenReply ToOpenReply(const OpenCase &open) {
  return {.fh = open.fh, .backing_id = open.backing_id};
}

template <size_t kSize>
std::string_view View(const WireBytes<kSize> &bytes) {
  return {bytes.data(), bytes.size()};
}

// A successful reply to kGoldenUnique: its header, then `body`.
std::string Reply(std::string_view body) {
  return absl::StrCat(View(EncodeReplyHeader(
                          kGoldenUnique, static_cast<uint32_t>(body.size()))),
                      body);
}

std::string EncodeReplyCase(const ReplyInput &input) {
  return std::visit(
      absl::Overload{
          [](const EntryCase &c) {
            return Reply(View(EncodeEntry(ToEntryReply(c))));
          },
          [](const AttrCase &c) {
            return Reply(View(EncodeAttr(c.attr, c.timeout)));
          },
          [](const OpenCase &c) {
            return Reply(View(EncodeOpen(ToOpenReply(c))));
          },
          [](const CreateCase &c) {
            return Reply(
                View(EncodeCreate(ToEntryReply(c.entry), ToOpenReply(c.open))));
          },
          [](const WrittenCase &c) {
            return Reply(View(EncodeWritten(c.size)));
          },
          [](const CopiedCase &c) {
            return Reply(View(EncodeCopied(
                c.wide ? CopyWidth::kWide : CopyWidth::kNarrow, c.bytes)));
          },
          [](const LseekCase &c) { return Reply(View(EncodeLseek(c.offset))); },
          [](const XattrSizeCase &c) {
            return Reply(View(EncodeXattrSize(c.size)));
          },
          [](const StatfsCase &c) {
            return Reply(View(EncodeStatfs(c.stats)));
          },
          [](const IoctlCase &c) {
            return Reply(EncodeIoctl(c.result, c.out));
          },
          [](const ErrorCase &c) {
            // Every case's errno is nonzero (ReplyCases).
            absl::StatusOr<ReplyError> error = ReplyError::FromErrno(c.errnum);
            return error.ok() ? std::string(View(
                                    EncodeErrorReply(kGoldenUnique, *error)))
                              : error.status().ToString();
          },
          [](const EmptyCase &) { return Reply(""); },
          [](const EmptyBufferCase &) { return Reply(""); }},
      input);
}

std::string EncodeDirentCase(const DirentCase &c) {
  std::string buffer(c.size, '\0');
  DirentWriter writer(buffer);
  for (const DirentInput &entry : c.entries) {
    bool added =
        entry.plus.has_value()
            ? writer.AddPlus(entry.name, ToEntryReply(*entry.plus),
                             entry.next_offset)
            : writer.Add(entry.name, entry.ino, entry.mode, entry.next_offset);
    if (!added) break;
  }
  buffer.resize(writer.size());
  return buffer;
}

// dcfs's reply to the case's offer (fuse_init_policy.h); a refusal, which
// no recorded offer causes, as its message, which matches no golden.
std::string EncodeInitCase(const InitCase &c) {
  InitOffer offer = {.major = kFuseProtocolMajor,
                     .minor = c.minor,
                     .max_readahead = c.max_readahead,
                     .flags = c.flags};
  absl::StatusOr<InitChoice> choice =
      ChooseInit(offer, c.max_backing_stack_depth, kPageSize);
  if (!choice.ok()) return choice.status().ToString();
  // dcfs sends its own minor, 46 (kFuseProtocolMinor; Product's ruling 1,
  // 2026-12-21: the kernel reads the daemon's minor only below 24, note
  // section 3); the golden is libfuse's bytes, whose minor is 45.
  return WithLibfuseMinor(
      Reply(View(EncodeInit(choice->grants, choice->limits))));
}

}  // namespace

std::vector<ReplyCase> ReplyCases() {
  absl::Duration forever = absl::InfiniteDuration();
  absl::Duration zero = absl::ZeroDuration();
  struct statvfs stats = {};
  stats.f_bsize = kSize;
  stats.f_frsize = kMode;
  stats.f_blocks = kLarge;
  stats.f_bfree = kGeneration;
  stats.f_bavail = kFh;
  stats.f_files = kNode;
  stats.f_ffree = kBackingId;
  stats.f_namemax = kNameMax;
  return {
      {.name = "entry_infinite", .input = SomeEntry(forever, forever)},
      {.name = "entry_zero", .input = SomeEntry(zero, zero)},
      {.name = "entry_whole_and_fractional_seconds",
       .input = SomeEntry(absl::Seconds(kWholeSeconds),
                          absl::Milliseconds(kSecondAndAHalfMs))},
      {.name = "entry_negative", .input = EntryCase{.entry_timeout = forever}},
      {.name = "attr_infinite",
       .input = AttrCase{.attr = SomeStat(), .timeout = forever}},
      {.name = "attr_zero",
       .input = AttrCase{.attr = SomeStat(), .timeout = zero}},
      {.name = "open_declined", .input = OpenCase{.fh = kFh}},
      {.name = "open_passthrough",
       .input = OpenCase{.fh = kFh, .backing_id = kBackingId}},
      {.name = "create_declined",
       .input =
           CreateCase{.entry = SomeEntry(forever, zero), .open = {.fh = kFh}}},
      {.name = "create_passthrough",
       .input = CreateCase{.entry = SomeEntry(forever, forever),
                           .open = {.fh = kFh, .backing_id = kBackingId}}},
      {.name = "written", .input = WrittenCase{.size = kSize}},
      {.name = "copied_narrow_at_the_clamp",
       .input = CopiedCase{.wide = false, .bytes = kNarrowCopyLimit}},
      {.name = "copied_wide",
       .input = CopiedCase{.wide = true, .bytes = kLarge}},
      {.name = "lseek",
       .input = LseekCase{.offset = static_cast<int64_t>(kLarge)}},
      {.name = "xattr_size", .input = XattrSizeCase{.size = kSize}},
      {.name = "statfs", .input = StatfsCase{.stats = stats}},
      {.name = "ioctl_output",
       .input = IoctlCase{.result = 0, .out = "output"}},
      {.name = "ioctl_negative_result", .input = IoctlCase{.result = -ENOTTY}},
      {.name = "ioctl_zero_without_output", .input = IoctlCase{}},
      {.name = "error_enoent", .input = ErrorCase{.errnum = ENOENT}},
      {.name = "error_negative_errno", .input = ErrorCase{.errnum = -EIO}},
      {.name = "error_beyond_the_kernels",
       .input = ErrorCase{.errnum = kBeyondTheKernelsErrors}},
      {.name = "empty", .input = EmptyCase{}},
      {.name = "empty_by_buffer", .input = EmptyBufferCase{}},
  };
}

std::vector<DirentCase> DirentCases() {
  // Names of 1, 7, 8 and 255 bytes: no padding is never needed (the name
  // follows 24 bytes), 7 and 8 pad to the same size, 255 is the longest.
  constexpr size_t kSeven = 7;
  constexpr size_t kEight = 8;
  std::vector<DirentInput> names;
  uint64_t offset = 1;
  for (size_t size : {size_t{1}, kSeven, kEight, kNameMax}) {
    names.push_back({.name = std::string(size, 'n'),
                     .ino = kNode + offset,
                     .mode = (offset % 2 == 0 ? S_IFDIR : S_IFREG) | kMode,
                     .next_offset = offset});
    ++offset;
  }
  size_t all = 0;
  for (const DirentInput &entry : names) {
    all += DirentWriter::Size(entry.name.size());
  }
  // chosen: next offsets unlike the entry's generation (kGeneration) and
  // every other field.
  constexpr uint64_t kPlusOffset = 40;
  DirentInput plus = {
      .name = "plus1",
      .next_offset = kPlusOffset,
      .plus = SomeEntry(absl::InfiniteDuration(), absl::InfiniteDuration())};
  DirentInput negative = {
      .name = "plus2", .next_offset = kPlusOffset + 1, .plus = EntryCase{}};
  size_t plus_size = DirentWriter::PlusSize(plus.name.size());
  return {
      {.name = "dirents", .size = all, .entries = names},
      // The last entry is one byte short of room, so it is left out.
      {.name = "dirents_until_full", .size = all - 1, .entries = names},
      {.name = "direntplus",
       .size = 2 * plus_size,
       .entries = {plus, negative}},
  };
}

std::vector<InvalInodeCase> InvalInodeCases() {
  return {
      // dcfs's: the attributes alone (SessionLoop::DropAttributes).
      {.name = "inval_inode_attributes",
       .nodeid = kNode,
       .offset = -1,
       .length = 0},
      {.name = "inval_inode_range",
       .nodeid = kNode,
       .offset = static_cast<int64_t>(kSize),
       .length = static_cast<int64_t>(kLarge)},
  };
}

std::vector<InitCase> InitCases() {
  std::vector<InitCase> cases;
  for (std::string_view series : {"6.12", "6.18", "7.3"}) {
    std::optional<InitOfferFacts> offer = RecordedInitOffer(series);
    if (!offer.has_value()) continue;
    cases.push_back({.name = absl::StrCat("init_linux_", series),
                     .minor = offer->minor,
                     .max_readahead = offer->max_readahead,
                     .flags = offer->flags,
                     .max_backing_stack_depth = kBackingStackDepth});
  }
  return cases;
}

GoldenSet FuseWireEncodings() {
  GoldenSet goldens;
  for (const ReplyCase &c : ReplyCases()) {
    goldens.emplace_back(c.name, EncodeReplyCase(c.input));
  }
  for (const DirentCase &c : DirentCases()) {
    goldens.emplace_back(c.name, EncodeDirentCase(c));
  }
  for (const InvalInodeCase &c : InvalInodeCases()) {
    goldens.emplace_back(
        c.name,
        std::string(View(EncodeInvalInode(c.nodeid, c.offset, c.length))));
  }
  for (const InitCase &c : InitCases()) {
    goldens.emplace_back(c.name, EncodeInitCase(c));
  }
  return goldens;
}

namespace {

std::string Fh(std::optional<uint64_t> fh) {
  return fh.has_value() ? absl::StrCat(" fh=", *fh) : " fh=none";
}
std::string Fh(uint64_t fh) { return absl::StrCat(" fh=", fh); }

std::string Hex(std::span<const char> data) {
  return absl::BytesToHexString(std::string_view(data.data(), data.size()));
}

uint32_t ValidBits(const AttrChanges &c) {
  return (c.mode ? FATTR_MODE : 0) | (c.uid ? FATTR_UID : 0) |
         (c.gid ? FATTR_GID : 0) | (c.size ? FATTR_SIZE : 0) |
         (c.atime ? FATTR_ATIME : 0) | (c.mtime ? FATTR_MTIME : 0) |
         (c.atime_now ? FATTR_ATIME_NOW : 0) |
         (c.mtime_now ? FATTR_MTIME_NOW : 0) | (c.ctime ? FATTR_CTIME : 0) |
         (c.kill_suidgid ? FATTR_KILL_SUIDGID : 0);
}

// The op, its umask and its fields, as Describe spells them.
struct Described {
  std::string_view op;
  uint32_t umask = 0;
  std::string fields;
};

Described D(std::string_view op, uint32_t umask, std::string fields) {
  return {.op = op, .umask = umask, .fields = std::move(fields)};
}

Described DescribeBody(const RequestBody &body) {
  return std::visit(
      absl::Overload{
          [](const LookupRequest &r) -> Described {
            return D("lookup", 0, absl::StrCat(" name=", r.name));
          },
          [](const ForgetRequest &r) -> Described {
            return D("forget", 0, absl::StrCat(" nlookup=", r.nlookup));
          },
          [](const BatchForgetRequest &r) -> Described {
            std::string fields;
            for (const ForgetOne &one : r.forgets) {
              absl::StrAppend(&fields, " ", one.nodeid, ":", one.nlookup);
            }
            return D("batch_forget", 0, fields);
          },
          [](const GetattrRequest &r) -> Described {
            return D("getattr", 0, Fh(r.fh));
          },
          [](const SetattrRequest &r) -> Described {
            return D("setattr", 0,
                     absl::StrCat(
                         " valid=", absl::Hex(ValidBits(r.changes)),
                         " unnamed=", static_cast<int>(r.changes.unnamed_bits),
                         Fh(r.fh), " mode=", r.mode, " uid=", r.uid,
                         " gid=", r.gid, " size=", r.size, " atime=", r.atime,
                         ".", r.atimensec, " mtime=", r.mtime, ".", r.mtimensec,
                         " ctime=", r.ctime, ".", r.ctimensec));
          },
          [](const ReadlinkRequest &) -> Described {
            return D("readlink", 0, "");
          },
          [](const MknodRequest &r) -> Described {
            return D("mknod", r.umask,
                     absl::StrCat(" name=", r.name, " mode=", r.mode,
                                  " rdev=", r.rdev));
          },
          [](const MkdirRequest &r) -> Described {
            return D("mkdir", r.umask,
                     absl::StrCat(" name=", r.name, " mode=", r.mode));
          },
          [](const UnlinkRequest &r) -> Described {
            return D("unlink", 0, absl::StrCat(" name=", r.name));
          },
          [](const RmdirRequest &r) -> Described {
            return D("rmdir", 0, absl::StrCat(" name=", r.name));
          },
          [](const SymlinkRequest &r) -> Described {
            return D("symlink", 0,
                     absl::StrCat(" name=", r.name, " target=", r.target));
          },
          [](const RenameRequest &r) -> Described {
            return D("rename", 0,
                     absl::StrCat(" newdir=", r.newdir, " flags=", r.flags,
                                  " old=", r.oldname, " new=", r.newname));
          },
          [](const LinkRequest &r) -> Described {
            return D(
                "link", 0,
                absl::StrCat(" oldnode=", r.oldnodeid, " new=", r.newname));
          },
          [](const OpenRequest &r) -> Described {
            return D("open", 0, absl::StrCat(" flags=", r.flags));
          },
          [](const OpendirRequest &r) -> Described {
            return D("opendir", 0, absl::StrCat(" flags=", r.flags));
          },
          [](const ReadRequest &r) -> Described {
            return D("read", 0,
                     absl::StrCat(Fh(r.fh), " offset=", r.offset,
                                  " size=", r.size, " flags=", r.flags));
          },
          [](const ReaddirRequest &r) -> Described {
            return D(
                "readdir", 0,
                absl::StrCat(Fh(r.fh), " offset=", r.offset, " size=", r.size));
          },
          [](const ReaddirplusRequest &r) -> Described {
            return D(
                "readdirplus", 0,
                absl::StrCat(Fh(r.fh), " offset=", r.offset, " size=", r.size));
          },
          [](const WriteRequest &r) -> Described {
            return D("write", 0,
                     absl::StrCat(Fh(r.fh), " offset=", r.offset, " flags=",
                                  r.flags, " cache=", static_cast<int>(r.cache),
                                  " data=", Hex(r.data)));
          },
          [](const StatfsRequest &) -> Described { return D("statfs", 0, ""); },
          [](const ReleaseRequest &r) -> Described {
            return D(
                "release", 0,
                absl::StrCat(Fh(r.fh), " flags=", r.flags,
                             " flush=", static_cast<int>(r.flush),
                             " flock_unlock=", static_cast<int>(r.flock_unlock),
                             " lock_owner=", r.lock_owner));
          },
          [](const ReleasedirRequest &r) -> Described {
            return D("releasedir", 0,
                     absl::StrCat(Fh(r.fh), " flags=", r.flags));
          },
          [](const FsyncRequest &r) -> Described {
            return D("fsync", 0,
                     absl::StrCat(Fh(r.fh),
                                  " datasync=", static_cast<int>(r.datasync)));
          },
          [](const FsyncdirRequest &r) -> Described {
            return D("fsyncdir", 0,
                     absl::StrCat(Fh(r.fh),
                                  " datasync=", static_cast<int>(r.datasync)));
          },
          [](const SetxattrRequest &r) -> Described {
            return D("setxattr", 0,
                     absl::StrCat(" name=", r.name, " value=", Hex(r.value),
                                  " flags=", r.flags));
          },
          [](const GetxattrRequest &r) -> Described {
            return D("getxattr", 0,
                     absl::StrCat(" name=", r.name, " size=", r.size));
          },
          [](const ListxattrRequest &r) -> Described {
            return D("listxattr", 0, absl::StrCat(" size=", r.size));
          },
          [](const RemovexattrRequest &r) -> Described {
            return D("removexattr", 0, absl::StrCat(" name=", r.name));
          },
          [](const FlushRequest &r) -> Described {
            return D("flush", 0,
                     absl::StrCat(Fh(r.fh), " lock_owner=", r.lock_owner));
          },
          [](const AccessRequest &r) -> Described {
            return D("access", 0, absl::StrCat(" mask=", r.mask));
          },
          [](const CreateRequest &r) -> Described {
            return D("create", r.umask,
                     absl::StrCat(" name=", r.name, " mode=", r.mode,
                                  " flags=", r.flags));
          },
          [](const TmpfileRequest &r) -> Described {
            return D("tmpfile", r.umask,
                     absl::StrCat(" mode=", r.mode, " flags=", r.flags));
          },
          [](const FuseIoctlRequest &r) -> Described {
            return D("ioctl", 0,
                     absl::StrCat(Fh(r.fh), " flags=", r.flags, " cmd=", r.cmd,
                                  " arg=", r.arg, " in=", Hex(r.in),
                                  " out_size=", r.out_size));
          },
          [](const FallocateRequest &r) -> Described {
            return D("fallocate", 0,
                     absl::StrCat(Fh(r.fh), " offset=", r.offset,
                                  " length=", r.length, " mode=", r.mode));
          },
          [](const LseekRequest &r) -> Described {
            return D("lseek", 0,
                     absl::StrCat(Fh(r.fh), " offset=", r.offset,
                                  " whence=", r.whence));
          },
          [](const CopyFileRangeRequest &r) -> Described {
            return D("copy_file_range", 0,
                     absl::StrCat(Fh(r.fh_in), " off_in=", r.off_in,
                                  " node_out=", r.nodeid_out, Fh(r.fh_out),
                                  " off_out=", r.off_out, " length=", r.length,
                                  " flags=", r.flags));
          },
          [](const InitRequest &) -> Described { return D("init", 0, ""); },
          [](const DestroyRequest &) -> Described {
            return D("destroy", 0, "");
          },
          [](const InterruptRequest &r) -> Described {
            return D("interrupt", 0, absl::StrCat(" target=", r.target));
          },
          [](const UnsupportedRequest &) -> Described {
            return D("unsupported", 0, "");
          }},
      body);
}

}  // namespace

std::string Describe(const DecodedRequest &request) {
  Described d = DescribeBody(request.body);
  // libfuse's destroy op takes no request, so it has no caller to show.
  if (d.op == "destroy") return "destroy";
  const RequestHeader &h = request.header;
  return absl::StrCat(d.op, " node=", h.nodeid, " uid=", h.uid, " gid=", h.gid,
                      " pid=", h.pid, " umask=", d.umask, d.fields);
}

std::string WithLibfuseMinor(std::string message) {
  uint32_t minor = kLibfuseMinor;
  std::memcpy(message.data() + kInitMinorOffset, &minor, sizeof(minor));
  return message;
}

std::string FormatGoldens(const GoldenSet &goldens) {
  std::string text =
      "# libfuse 3.18.2's encoding of each case of\n"
      "# dcfs/testonly/fuse_wire_cases.cc, in hex. Made by\n"
      "#   bazel run //dcfs/testonly:fuse_wire_golden_gen \\\n"
      "#     > dcfs/fuse_wire_golden.txt\n"
      "# and kept when libfuse leaves the build, as the record of its\n"
      "# encoding (docs/plan/notes/own-fuse-protocol-2026-12-19.md, 4.1).\n"
      "# Not a list that only shrinks: a case is added or changed with its\n"
      "# encoder, and the file is made, never edited.\n"
      "# shrink-only: no\n";
  for (const auto &[name, bytes] : goldens) {
    absl::StrAppend(&text, name, " ", absl::BytesToHexString(bytes), "\n");
  }
  return text;
}

absl::StatusOr<GoldenSet> ParseGoldens(std::string_view text) {
  GoldenSet goldens;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (line.starts_with('#')) continue;
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    std::string bytes;
    if (fields.size() != 2 || !absl::HexStringToBytes(fields[1], &bytes)) {
      return InvalidArgumentErrorBuilder()
             << "not a golden line (a name, a space, hex): " << line;
    }
    goldens.emplace_back(std::string(fields[0]), std::move(bytes));
  }
  return goldens;
}

std::string FormatRequestGoldens(const std::vector<DecodeCase> &cases) {
  std::string text =
      "# libfuse 3.18.2's decoding of each request of\n"
      "# dcfs/testonly/fuse_wire_libfuse.cc's DecodeMessages: a name, the\n"
      "# message in hex as the kernel sends it, then the arguments libfuse\n"
      "# hands the op, as dcfs/testonly/fuse_wire_cases.h's Describe spells\n"
      "# them. Made by\n"
      "#   bazel run //dcfs/testonly:fuse_wire_golden_gen -- requests \\\n"
      "#     > dcfs/fuse_wire_request_golden.txt\n"
      "# and kept when libfuse leaves the build, as the record of its\n"
      "# decoding (docs/plan/notes/own-fuse-protocol-2026-12-19.md, 4.1).\n"
      "# Not a list that only shrinks: a case is added or changed with its\n"
      "# decoder, and the file is made, never edited.\n"
      "# shrink-only: no\n";
  for (const DecodeCase &c : cases) {
    absl::StrAppend(&text, c.name, " ", absl::BytesToHexString(c.message), " ",
                    c.libfuse, "\n");
  }
  return text;
}

absl::StatusOr<std::vector<DecodeCase>> ParseRequestGoldens(
    std::string_view text) {
  std::vector<DecodeCase> cases;
  for (std::string_view line : absl::StrSplit(text, '\n', absl::SkipEmpty())) {
    if (line.starts_with('#')) continue;
    // The name, the message and the decoding; the decoding has spaces of
    // its own, so it is the rest of the line.
    constexpr size_t kFields = 3;
    std::vector<std::string_view> fields = absl::StrSplit(
        line, absl::MaxSplits(' ', static_cast<int>(kFields) - 1));
    std::string message;
    if (fields.size() != kFields ||
        !absl::HexStringToBytes(fields[1], &message)) {
      return InvalidArgumentErrorBuilder()
             << "not a request golden line (a name, hex, a decoding): " << line;
    }
    cases.push_back({.name = std::string(fields[0]),
                     .message = std::move(message),
                     .libfuse = std::string(fields[2])});
  }
  return cases;
}

}  // namespace dcfs
