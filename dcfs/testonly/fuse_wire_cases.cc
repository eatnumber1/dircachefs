// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/fuse_wire_cases.h"

#include <linux/fuse.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/functional/overload.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/testonly/fuse_init_offers.h"

namespace dcfs {
namespace {

// What DirCacheFS::Init asks for as max_backing_stack_depth over a backing
// file system that is not stacked: FUSE_BACKING_STACKED_OVER, 1
// (dcfs/dir_cache_fs.cc, DirCacheFS::Init).
constexpr uint32_t kBackingStackDepth = 1;

}  // namespace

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
          [](const StatxRequest &) -> Described {
            return D("unsupported", 0, "");
          },
          [](const SyncfsRequest &) -> Described {
            return D("unsupported", 0, "");
          },
          [](const GetlkRequest &) -> Described {
            return D("unsupported", 0, "");
          },
          [](const SetlkRequest &) -> Described {
            return D("unsupported", 0, "");
          },
          [](const PollRequest &) -> Described {
            return D("unsupported", 0, "");
          },
          [](const UnsupportedRequest &) -> Described {
            return D("unsupported", 0, "");
          }},
      body);
}

}  // namespace

std::string Describe(const DecodedRequest &request) {
  Described d = DescribeBody(request.body);
  // DESTROY has no caller worth showing.
  if (d.op == "destroy") return "destroy";
  const RequestHeader &h = request.header;
  return absl::StrCat(d.op, " node=", h.nodeid, " uid=", h.uid, " gid=", h.gid,
                      " pid=", h.pid, " umask=", d.umask, d.fields);
}

}  // namespace dcfs
