// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/fuse_wire_libfuse.h"

#define FUSE_USE_VERSION FUSE_MAKE_VERSION(3, 18)

// <sys/uio.h> only includes this header, which defines struct iovec, with
// no `IWYU pragma: export`, so misc-include-cleaner wants it named.
#include <bits/types/struct_iovec.h>
#include <sys/stat.h>
#include <sys/types.h>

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

#include "absl/cleanup/cleanup.h"
#include "absl/functional/any_invocable.h"
#include "absl/functional/overload.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "dcfs/status.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/fuse_wire_cases.h"
#include "dcfs/testonly/libfuse_capabilities.h"
#include "fuse_kernel.h"
#include "fuse_lowlevel.h"
#include "fuse_opt.h"

namespace dcfs {
namespace {

// What a session's callbacks share, reached through its userdata.
struct Capture {
  // Every message the session wrote, in order.
  std::vector<std::string> written;
  // What the next GETATTR or COPY_FILE_RANGE replies.
  absl::AnyInvocable<void(fuse_req_t)> reply;
  // DirCacheFS::Init's choice for the INIT of the session.
  uint32_t max_backing_stack_depth = 0;
  // What RequestCapabilities said at INIT.
  absl::Status init_status;
  // The arguments of every request libfuse decoded, as Describe spells them.
  std::vector<std::string> records;
};

Capture &CaptureOf(fuse_req_t req) {
  return *static_cast<Capture *>(fuse_req_userdata(req));
}

ssize_t CaptureWritev(int /*fd*/, struct iovec *iov, int count,
                      void *userdata) {
  auto *capture = static_cast<Capture *>(userdata);
  std::string message;
  ssize_t total = 0;
  for (const struct iovec &part : std::span(iov, static_cast<size_t>(count))) {
    message.append(static_cast<const char *>(part.iov_base), part.iov_len);
    total += static_cast<ssize_t>(part.iov_len);
  }
  capture->written.push_back(std::move(message));
  return total;
}

// The session is fed by fuse_session_process_buf only, but
// fuse_session_custom_io needs a read callback.
ssize_t NoRead(int /*fd*/, void * /*buf*/, size_t /*size*/,
               void * /*userdata*/) {
  errno = ENOSYS;
  return -1;
}

// DirCacheFS::Init's capability choices, run on libfuse's own INIT
// (dcfs/testonly/libfuse_capabilities.h). A refusal, which no recorded offer
// causes, is kept for Session to report.
void InitAsDirCacheFsDoes(void *userdata, struct fuse_conn_info *conn) {
  auto *capture = static_cast<Capture *>(userdata);
  capture->init_status =
      RequestCapabilities(*conn, capture->max_backing_stack_depth).status();
}

void ReplyGetattr(fuse_req_t req, fuse_ino_t /*ino*/,
                  struct fuse_file_info * /*fi*/) {
  CaptureOf(req).reply(req);
}

void ReplyCopy(fuse_req_t req, fuse_ino_t /*ino_in*/, off_t /*off_in*/,
               struct fuse_file_info * /*fi_in*/, fuse_ino_t /*ino_out*/,
               off_t /*off_out*/, struct fuse_file_info * /*fi_out*/,
               size_t /*len*/, int /*flags*/) {
  CaptureOf(req).reply(req);
}

// A forged request: fuse_in_header for `opcode`, then `arg`.
template <typename Arg>
std::string Request(uint32_t opcode, const Arg &arg) {
  fuse_in_header header = {};
  header.len = sizeof(header) + sizeof(arg);
  header.opcode = opcode;
  header.unique = kGoldenUnique;
  header.nodeid = FUSE_ROOT_ID;
  std::string message(reinterpret_cast<const char *>(&header), sizeof(header));
  message.append(reinterpret_cast<const char *>(&arg), sizeof(arg));
  return message;
}

void Process(struct fuse_session *se, std::string message) {
  struct fuse_buf buf = {.size = message.size(),
                         .flags = static_cast<fuse_buf_flags>(0),
                         .mem = message.data()};
  fuse_session_process_buf(se, &buf);
}

// A libfuse session whose INIT was answered for `init`, writing into
// `capture`; destroyed with the returned cleanup.
absl::StatusOr<struct fuse_session *> Session(
    Capture &capture, const InitCase &init,
    const struct fuse_lowlevel_ops &ops) {
  // fuse_session_new wants an argv[0] for its messages; fuse_opt_add_arg
  // copies it into an argv of libfuse's own.
  struct fuse_args args = FUSE_ARGS_INIT(0, nullptr);
  absl::Cleanup free_args = [&args] { fuse_opt_free_args(&args); };
  if (fuse_opt_add_arg(&args, "fuse_wire_libfuse") != 0) {
    return InternalErrorBuilder() << "fuse_opt_add_arg";
  }
  struct fuse_session *se =
      fuse_session_new(&args, &ops, sizeof(ops), &capture);
  if (se == nullptr) return InternalErrorBuilder() << "fuse_session_new";
  absl::Cleanup destroy = [se] { fuse_session_destroy(se); };
  struct fuse_custom_io io = {.writev = CaptureWritev, .read = NoRead};
  ASSIGN_OR_RETURN(int null, ReleasedDevNull());
  if (fuse_session_custom_io(se, &io, sizeof(io), null) != 0) {
    return InternalErrorBuilder() << "fuse_session_custom_io";
  }

  capture.max_backing_stack_depth = init.max_backing_stack_depth;
  fuse_init_in in = {};
  in.major = FUSE_KERNEL_VERSION;
  in.minor = init.minor;
  in.max_readahead = init.max_readahead;
  in.flags = static_cast<uint32_t>(init.flags);
  // flags2 is the upper half of the 64-bit flags.
  constexpr int kFlags2Shift = 32;
  in.flags2 = static_cast<uint32_t>(init.flags >> kFlags2Shift);
  Process(se, Request(FUSE_INIT, in));
  RETURN_IF_ERROR(capture.init_status);
  if (capture.written.size() != 1) {
    return InternalErrorBuilder()
           << "INIT wrote " << capture.written.size() << " messages, not one";
  }
  std::move(destroy).Cancel();
  return se;
}

// The ops libfuse keeps once dcfs dispatches every other request itself
// (docs/plan/notes/own-fuse-protocol-2026-12-19.md, section 5d): INIT,
// through DirCacheFS's choices, and no DESTROY here (the session's userdata
// is no DirCacheFS). libfuse's INIT defaults that follow from filled ops
// (READDIRPLUS_AUTO for both readdirs, a lock flag for a lock op) then
// come from no op; GETATTR and COPY_FILE_RANGE, which reply the case, fill
// none that do.
struct fuse_lowlevel_ops ReplyOps() {
  struct fuse_lowlevel_ops ops = {};
  ops.init = InitAsDirCacheFsDoes;
  ops.getattr = ReplyGetattr;
  ops.copy_file_range = ReplyCopy;
  return ops;
}

struct fuse_entry_param ToEntryParam(const EntryCase &entry) {
  struct fuse_entry_param param = {};
  param.ino = entry.nodeid;
  param.generation = entry.generation;
  param.attr = entry.attr;
  // dcfs's conversion (dcfs/fuse_request.cc).
  param.attr_timeout = absl::ToDoubleSeconds(entry.attr_timeout);
  param.entry_timeout = absl::ToDoubleSeconds(entry.entry_timeout);
  return param;
}

struct fuse_file_info ToFileInfo(const OpenCase &open) {
  struct fuse_file_info fi = {};
  fi.fh = open.fh;
  if (open.backing_id.has_value()) fi.backing_id = *open.backing_id;
  return fi;
}

// libfuse's own reply for `input`, the bytes the golden file records and
// that //dcfs:fuse_wire must equal.
void ReplyWithLibfuse(fuse_req_t req, const ReplyInput &input) {
  std::visit(
      absl::Overload{
          [&](const EntryCase &c) {
            struct fuse_entry_param param = ToEntryParam(c);
            fuse_reply_entry(req, &param);
          },
          [&](const AttrCase &c) {
            fuse_reply_attr(req, &c.attr, absl::ToDoubleSeconds(c.timeout));
          },
          [&](const OpenCase &c) {
            struct fuse_file_info fi = ToFileInfo(c);
            fuse_reply_open(req, &fi);
          },
          [&](const CreateCase &c) {
            struct fuse_entry_param param = ToEntryParam(c.entry);
            struct fuse_file_info fi = ToFileInfo(c.open);
            fuse_reply_create(req, &param, &fi);
          },
          [&](const WrittenCase &c) { fuse_reply_write(req, c.size); },
          [&](const CopiedCase &c) { fuse_reply_write(req, c.bytes); },
          [&](const LseekCase &c) { fuse_reply_lseek(req, c.offset); },
          [&](const XattrSizeCase &c) { fuse_reply_xattr(req, c.size); },
          [&](const StatfsCase &c) { fuse_reply_statfs(req, &c.stats); },
          [&](const IoctlCase &c) {
            fuse_reply_ioctl(req, c.result, c.out.data(), c.out.size());
          },
          [&](const ErrorCase &c) { fuse_reply_err(req, c.errnum); },
          [&](const EmptyCase &) { fuse_reply_err(req, 0); },
          [&](const EmptyBufferCase &) { fuse_reply_buf(req, nullptr, 0); }},
      input);
}

// The request a reply case answers: a copy's reply depends on which copy
// opcode asked (fuse_reply_write), every other reply on nothing.
std::string RequestFor(const ReplyInput &input) {
  const auto *copied = std::get_if<CopiedCase>(&input);
  if (copied == nullptr) return Request(FUSE_GETATTR, fuse_getattr_in{});
  return Request(copied->wide ? FUSE_COPY_FILE_RANGE_64 : FUSE_COPY_FILE_RANGE,
                 fuse_copy_file_range_in{});
}

absl::Status AddReplies(GoldenSet &goldens, const InitCase &init) {
  Capture capture;
  ASSIGN_OR_RETURN(struct fuse_session * se,
                   Session(capture, init, ReplyOps()));
  absl::Cleanup destroy = [se] { fuse_session_destroy(se); };
  for (const ReplyCase &c : ReplyCases()) {
    capture.reply = [&c](fuse_req_t req) { ReplyWithLibfuse(req, c.input); };
    size_t before = capture.written.size();
    Process(se, RequestFor(c.input));
    if (capture.written.size() != before + 1) {
      return InternalErrorBuilder() << c.name << " wrote no reply";
    }
    goldens.emplace_back(c.name, capture.written.back());
  }
  return absl::OkStatus();
}

void AddDirents(GoldenSet &goldens) {
  for (const DirentCase &c : DirentCases()) {
    std::string buffer(c.size, '\0');
    size_t used = 0;
    for (const DirentInput &entry : c.entries) {
      // dcfs's AppendDirEntries (dcfs/fuse_request.cc): an entry that does
      // not fit is measured, not written, and ends the reply.
      size_t size = 0;
      if (entry.plus.has_value()) {
        struct fuse_entry_param param = ToEntryParam(*entry.plus);
        size = fuse_add_direntry_plus(
            nullptr, buffer.data() + used, buffer.size() - used,
            entry.name.c_str(), &param, static_cast<off_t>(entry.next_offset));
      } else {
        struct stat st = {};
        st.st_ino = entry.ino;
        st.st_mode = entry.mode;
        size = fuse_add_direntry(nullptr, buffer.data() + used,
                                 buffer.size() - used, entry.name.c_str(), &st,
                                 static_cast<off_t>(entry.next_offset));
      }
      if (size > buffer.size() - used) break;
      used += size;
    }
    buffer.resize(used);
    goldens.emplace_back(c.name, std::move(buffer));
  }
}

absl::Status AddInvalInodes(GoldenSet &goldens, const InitCase &init) {
  Capture capture;
  ASSIGN_OR_RETURN(struct fuse_session * se,
                   Session(capture, init, ReplyOps()));
  absl::Cleanup destroy = [se] { fuse_session_destroy(se); };
  for (const InvalInodeCase &c : InvalInodeCases()) {
    int err =
        fuse_lowlevel_notify_inval_inode(se, c.nodeid, c.offset, c.length);
    if (err != 0) return ErrnoToStatus(-err, c.name);
    goldens.emplace_back(c.name, capture.written.back());
  }
  return absl::OkStatus();
}

absl::Status AddInits(GoldenSet &goldens) {
  for (const InitCase &c : InitCases()) {
    Capture capture;
    ASSIGN_OR_RETURN(struct fuse_session * se, Session(capture, c, ReplyOps()));
    fuse_session_destroy(se);
    goldens.emplace_back(c.name, capture.written.front());
  }
  return absl::OkStatus();
}

// ---- Decoding: what libfuse hands dcfs's ops for each request ----

// Records the arguments libfuse decoded for a request on `node`, as
// Describe (fuse_wire_cases.h) spells them: the op, the node, the caller
// (fuse_req_ctx: the umask is nonzero only for the four requests that carry
// one), then `fields`.
void Record(fuse_req_t req, std::string_view op, fuse_ino_t node,
            std::string_view fields) {
  const struct fuse_ctx *ctx = fuse_req_ctx(req);
  CaptureOf(req).records.push_back(
      absl::StrCat(op, " node=", node, " uid=", ctx->uid, " gid=", ctx->gid,
                   " pid=", ctx->pid, " umask=", ctx->umask, fields));
}

// Records, then answers ENOSYS, which frees the request.
void Answer(fuse_req_t req, std::string_view op, fuse_ino_t node,
            std::string_view fields) {
  Record(req, op, node, fields);
  fuse_reply_err(req, ENOSYS);
}

std::string Fh(const struct fuse_file_info *fi) {
  return fi == nullptr ? " fh=none" : absl::StrCat(" fh=", fi->fh);
}

std::string Hex(const void *data, size_t size) {
  return absl::BytesToHexString(
      std::string_view(static_cast<const char *>(data), size));
}

void RecordLookup(fuse_req_t req, fuse_ino_t parent, const char *name) {
  Answer(req, "lookup", parent, absl::StrCat(" name=", name));
}
void RecordForget(fuse_req_t req, fuse_ino_t ino, uint64_t nlookup) {
  Record(req, "forget", ino, absl::StrCat(" nlookup=", nlookup));
  fuse_reply_none(req);
}
void RecordForgetMulti(fuse_req_t req, size_t count,
                       struct fuse_forget_data *forgets) {
  std::string fields;
  for (const struct fuse_forget_data &one : std::span(forgets, count)) {
    absl::StrAppend(&fields, " ", one.ino, ":", one.nlookup);
  }
  Record(req, "batch_forget", 0, fields);
  fuse_reply_none(req);
}
void RecordGetattr(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi) {
  Answer(req, "getattr", ino, Fh(fi));
}
// The bits of libfuse's `to_set` that dcfs's AttrChanges names one by one;
// it passes on one more, FUSE_SET_ATTR_KILL_SGID (lib/fuse_lowlevel.c:
// _do_setattr, libfuse 3.18.2), which Describe shows as unnamed.
constexpr uint32_t kNamedSetattrBits =
    FUSE_SET_ATTR_MODE | FUSE_SET_ATTR_UID | FUSE_SET_ATTR_GID |
    FUSE_SET_ATTR_SIZE | FUSE_SET_ATTR_ATIME | FUSE_SET_ATTR_MTIME |
    FUSE_SET_ATTR_ATIME_NOW | FUSE_SET_ATTR_MTIME_NOW | FUSE_SET_ATTR_CTIME |
    FUSE_SET_ATTR_KILL_SUID;

void RecordSetattr(fuse_req_t req, fuse_ino_t ino, struct stat *attr,
                   int to_set, struct fuse_file_info *fi) {
  auto valid = static_cast<uint32_t>(to_set);
  Answer(req, "setattr", ino,
         absl::StrCat(
             " valid=", absl::Hex(valid & kNamedSetattrBits),
             " unnamed=", static_cast<int>((valid & ~kNamedSetattrBits) != 0),
             Fh(fi), " mode=", attr->st_mode, " uid=", attr->st_uid, " gid=",
             attr->st_gid, " size=", static_cast<uint64_t>(attr->st_size),
             " atime=", static_cast<uint64_t>(attr->st_atim.tv_sec), ".",
             attr->st_atim.tv_nsec,
             " mtime=", static_cast<uint64_t>(attr->st_mtim.tv_sec), ".",
             attr->st_mtim.tv_nsec,
             " ctime=", static_cast<uint64_t>(attr->st_ctim.tv_sec), ".",
             attr->st_ctim.tv_nsec));
}
void RecordReadlink(fuse_req_t req, fuse_ino_t ino) {
  Answer(req, "readlink", ino, "");
}
void RecordMknod(fuse_req_t req, fuse_ino_t parent, const char *name,
                 mode_t mode, dev_t rdev) {
  Answer(req, "mknod", parent,
         absl::StrCat(" name=", name, " mode=", mode, " rdev=", rdev));
}
void RecordMkdir(fuse_req_t req, fuse_ino_t parent, const char *name,
                 mode_t mode) {
  Answer(req, "mkdir", parent, absl::StrCat(" name=", name, " mode=", mode));
}
void RecordUnlink(fuse_req_t req, fuse_ino_t parent, const char *name) {
  Answer(req, "unlink", parent, absl::StrCat(" name=", name));
}
void RecordRmdir(fuse_req_t req, fuse_ino_t parent, const char *name) {
  Answer(req, "rmdir", parent, absl::StrCat(" name=", name));
}
void RecordSymlink(fuse_req_t req, const char *link, fuse_ino_t parent,
                   const char *name) {
  Answer(req, "symlink", parent,
         absl::StrCat(" name=", name, " target=", link));
}
void RecordRename(fuse_req_t req, fuse_ino_t parent, const char *name,
                  fuse_ino_t newparent, const char *newname,
                  unsigned int flags) {
  Answer(req, "rename", parent,
         absl::StrCat(" newdir=", newparent, " flags=", flags, " old=", name,
                      " new=", newname));
}
void RecordLink(fuse_req_t req, fuse_ino_t ino, fuse_ino_t newparent,
                const char *newname) {
  Answer(req, "link", newparent,
         absl::StrCat(" oldnode=", ino, " new=", newname));
}
void RecordOpen(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi) {
  Answer(req, "open", ino, absl::StrCat(" flags=", fi->flags));
}
void RecordRead(fuse_req_t req, fuse_ino_t ino, size_t size, off_t off,
                struct fuse_file_info *fi) {
  Answer(req, "read", ino,
         absl::StrCat(Fh(fi), " offset=", off, " size=", size,
                      " flags=", fi->flags));
}
void RecordWrite(fuse_req_t req, fuse_ino_t ino, const char *buf, size_t size,
                 off_t off, struct fuse_file_info *fi) {
  Answer(req, "write", ino,
         absl::StrCat(Fh(fi), " offset=", off, " flags=", fi->flags,
                      " cache=", fi->writepage, " data=", Hex(buf, size)));
}
void RecordFlush(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi) {
  Answer(req, "flush", ino,
         absl::StrCat(Fh(fi), " lock_owner=", fi->lock_owner));
}
void RecordRelease(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi) {
  Answer(req, "release", ino,
         absl::StrCat(Fh(fi), " flags=", fi->flags, " flush=", fi->flush,
                      " flock_unlock=", fi->flock_release,
                      " lock_owner=", fi->lock_owner));
}
void RecordFsync(fuse_req_t req, fuse_ino_t ino, int datasync,
                 struct fuse_file_info *fi) {
  Answer(req, "fsync", ino, absl::StrCat(Fh(fi), " datasync=", datasync));
}
void RecordOpendir(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi) {
  Answer(req, "opendir", ino, absl::StrCat(" flags=", fi->flags));
}
void RecordReaddir(fuse_req_t req, fuse_ino_t ino, size_t size, off_t off,
                   struct fuse_file_info *fi) {
  Answer(req, "readdir", ino,
         absl::StrCat(Fh(fi), " offset=", off, " size=", size));
}
void RecordReaddirplus(fuse_req_t req, fuse_ino_t ino, size_t size, off_t off,
                       struct fuse_file_info *fi) {
  Answer(req, "readdirplus", ino,
         absl::StrCat(Fh(fi), " offset=", off, " size=", size));
}
void RecordReleasedir(fuse_req_t req, fuse_ino_t ino,
                      struct fuse_file_info *fi) {
  Answer(req, "releasedir", ino, absl::StrCat(Fh(fi), " flags=", fi->flags));
}
void RecordFsyncdir(fuse_req_t req, fuse_ino_t ino, int datasync,
                    struct fuse_file_info *fi) {
  Answer(req, "fsyncdir", ino, absl::StrCat(Fh(fi), " datasync=", datasync));
}
void RecordStatfs(fuse_req_t req, fuse_ino_t ino) {
  Answer(req, "statfs", ino, "");
}
void RecordSetxattr(fuse_req_t req, fuse_ino_t ino, const char *name,
                    const char *value, size_t size, int flags) {
  Answer(req, "setxattr", ino,
         absl::StrCat(" name=", name, " value=", Hex(value, size),
                      " flags=", flags));
}
void RecordGetxattr(fuse_req_t req, fuse_ino_t ino, const char *name,
                    size_t size) {
  Answer(req, "getxattr", ino, absl::StrCat(" name=", name, " size=", size));
}
void RecordListxattr(fuse_req_t req, fuse_ino_t ino, size_t size) {
  Answer(req, "listxattr", ino, absl::StrCat(" size=", size));
}
void RecordRemovexattr(fuse_req_t req, fuse_ino_t ino, const char *name) {
  Answer(req, "removexattr", ino, absl::StrCat(" name=", name));
}
void RecordAccess(fuse_req_t req, fuse_ino_t ino, int mask) {
  Answer(req, "access", ino, absl::StrCat(" mask=", mask));
}
void RecordCreate(fuse_req_t req, fuse_ino_t parent, const char *name,
                  mode_t mode, struct fuse_file_info *fi) {
  Answer(req, "create", parent,
         absl::StrCat(" name=", name, " mode=", mode, " flags=", fi->flags));
}
void RecordIoctl(fuse_req_t req, fuse_ino_t ino, unsigned int cmd, void *arg,
                 struct fuse_file_info *fi, unsigned int flags,
                 const void *in_buf, size_t in_bufsz, size_t out_bufsz) {
  Answer(req, "ioctl", ino,
         absl::StrCat(Fh(fi), " flags=", flags, " cmd=", cmd,
                      " arg=", reinterpret_cast<uintptr_t>(arg),
                      " in=", Hex(in_buf, in_bufsz), " out_size=", out_bufsz));
}
void RecordFallocate(fuse_req_t req, fuse_ino_t ino, int mode, off_t offset,
                     off_t length, struct fuse_file_info *fi) {
  Answer(req, "fallocate", ino,
         absl::StrCat(Fh(fi), " offset=", offset, " length=", length,
                      " mode=", mode));
}
void RecordCopyFileRange(fuse_req_t req, fuse_ino_t ino_in, off_t off_in,
                         struct fuse_file_info *fi_in, fuse_ino_t ino_out,
                         off_t off_out, struct fuse_file_info *fi_out,
                         size_t len, int flags) {
  Answer(req, "copy_file_range", ino_in,
         absl::StrCat(Fh(fi_in), " off_in=", off_in, " node_out=", ino_out,
                      Fh(fi_out), " off_out=", off_out, " length=", len,
                      " flags=", flags));
}
void RecordLseek(fuse_req_t req, fuse_ino_t ino, off_t off, int whence,
                 struct fuse_file_info *fi) {
  Answer(req, "lseek", ino,
         absl::StrCat(Fh(fi), " offset=", off, " whence=", whence));
}
void RecordTmpfile(fuse_req_t req, fuse_ino_t parent, mode_t mode,
                   struct fuse_file_info *fi) {
  Answer(req, "tmpfile", parent,
         absl::StrCat(" mode=", mode, " flags=", fi->flags));
}
void RecordDestroy(void *userdata) {
  static_cast<Capture *>(userdata)->records.emplace_back("destroy");
}

// An op for every request dcfs serves, recording what libfuse decoded.
struct fuse_lowlevel_ops RecordingOps() {
  struct fuse_lowlevel_ops ops = {};
  ops.init = InitAsDirCacheFsDoes;
  ops.destroy = RecordDestroy;
  ops.lookup = RecordLookup;
  ops.forget = RecordForget;
  ops.getattr = RecordGetattr;
  ops.setattr = RecordSetattr;
  ops.readlink = RecordReadlink;
  ops.mknod = RecordMknod;
  ops.mkdir = RecordMkdir;
  ops.unlink = RecordUnlink;
  ops.rmdir = RecordRmdir;
  ops.symlink = RecordSymlink;
  ops.rename = RecordRename;
  ops.link = RecordLink;
  ops.open = RecordOpen;
  ops.read = RecordRead;
  ops.write = RecordWrite;
  ops.flush = RecordFlush;
  ops.release = RecordRelease;
  ops.fsync = RecordFsync;
  ops.opendir = RecordOpendir;
  ops.readdir = RecordReaddir;
  ops.releasedir = RecordReleasedir;
  ops.fsyncdir = RecordFsyncdir;
  ops.statfs = RecordStatfs;
  ops.setxattr = RecordSetxattr;
  ops.getxattr = RecordGetxattr;
  ops.listxattr = RecordListxattr;
  ops.removexattr = RecordRemovexattr;
  ops.access = RecordAccess;
  ops.create = RecordCreate;
  ops.ioctl = RecordIoctl;
  ops.forget_multi = RecordForgetMulti;
  ops.fallocate = RecordFallocate;
  ops.readdirplus = RecordReaddirplus;
  ops.copy_file_range = RecordCopyFileRange;
  ops.lseek = RecordLseek;
  ops.tmpfile = RecordTmpfile;
  return ops;
}

// chosen: distinct values for every field of a message, header and body,
// so that a field read from the wrong place shows; a uid, gid and pid in
// the header of each message.
constexpr uint64_t kNode = 7;
constexpr uint64_t kOtherNode = 13;
constexpr uint64_t kFh = 11;
constexpr uint64_t kOtherFh = 12;
constexpr uint64_t kOffset = 8192;
constexpr uint32_t kSize = 4096;
constexpr uint32_t kOpenFlags = 0100002;
constexpr uint32_t kMode = 0100640;
constexpr uint32_t kUmask = 022;
constexpr uint32_t kRdev = 0x0801;
constexpr uint64_t kNlookup = 3;
constexpr uint64_t kLockOwner = 17;
constexpr uint32_t kCallerUid = 1000;
constexpr uint32_t kCallerGid = 100;
constexpr uint32_t kCallerPid = 4321;
constexpr uint64_t kTime = 1700000000;
constexpr uint32_t kNanoseconds = 999999999;
constexpr uint64_t kAboveTheClamp = 0xfffff001;
constexpr uint32_t kIoctlCmd = 0x80086601;
constexpr uint64_t kIoctlArg = 0x7ffe1000;
constexpr uint32_t kFlags = 3;
// A SETATTR's new owner and group, unlike the caller's.
constexpr uint32_t kOwnerUid = 2000;
constexpr uint32_t kOwnerGid = 200;
// SETXATTR's flags, unlike its value's size (XATTR_REPLACE).
constexpr uint32_t kXattrFlags = 2;
// COPY_FILE_RANGE's flags, unlike every other field of it (the kernel sends
// the caller's, which copy_file_range(2) takes as 0 today).
constexpr uint64_t kCopyFlags = 5;
constexpr std::string_view kWritten = "hello";
constexpr std::string_view kXattrValue = "abc";
constexpr std::string_view kIoctlIn = "io";
// chosen: a name longer than NAME_MAX (255).
constexpr size_t kLongName = 300;

// A message as the kernel sends it: fuse_in_header for `opcode` on `node`,
// then `args`.
std::string Message(uint32_t opcode, uint64_t node, std::string_view args) {
  fuse_in_header header = {};
  header.len = static_cast<uint32_t>(sizeof(header) + args.size());
  header.opcode = opcode;
  header.unique = kGoldenUnique;
  header.nodeid = node;
  header.uid = kCallerUid;
  header.gid = kCallerGid;
  header.pid = kCallerPid;
  return absl::StrCat(
      std::string_view(reinterpret_cast<const char *>(&header), sizeof(header)),
      args);
}

template <typename T>
std::string Raw(const T &value) {
  return {reinterpret_cast<const char *>(&value), sizeof(value)};
}

std::string Name(std::string_view name) {
  return absl::StrCat(name, std::string_view("\0", 1));
}

// `header` with bytes after it that no struct of protocol 7.46 has: what a
// later kernel appends when it grows a struct at its end.
std::string Longer(std::string_view header) {
  // chosen: one 64-bit field's worth, none of whose bytes is zero.
  constexpr size_t kGrowth = sizeof(uint64_t);
  return absl::StrCat(header, std::string(kGrowth, '\x7f'));
}

fuse_setattr_in Setattr(uint32_t valid) {
  fuse_setattr_in in = {};
  in.valid = valid;
  in.fh = kFh;
  in.size = kOffset;
  in.lock_owner = kLockOwner;
  in.atime = kTime;
  in.atimensec = kNanoseconds;
  in.mtime = kTime + 1;
  in.mtimensec = kNanoseconds - 1;
  in.ctime = kTime + 2;
  in.ctimensec = kNanoseconds - 2;
  in.mode = kMode;
  in.uid = kOwnerUid;
  in.gid = kOwnerGid;
  return in;
}

// One message of every opcode dcfs serves, and of the variants that decode
// differently (a handle or none, both renames, both copies).
std::vector<std::pair<std::string, std::string>> DecodeMessages() {
  fuse_read_in read = {.fh = kFh,
                       .offset = kOffset,
                       .size = kSize,
                       .read_flags = 0,
                       .lock_owner = kLockOwner,
                       .flags = kOpenFlags};
  fuse_release_in release = {.fh = kFh,
                             .flags = kOpenFlags,
                             .release_flags = FUSE_RELEASE_FLUSH,
                             .lock_owner = kLockOwner};
  fuse_fsync_in fsync = {.fh = kFh, .fsync_flags = FUSE_FSYNC_FDATASYNC};
  fuse_create_in create = {.flags = kOpenFlags, .mode = kMode, .umask = kUmask};
  fuse_write_in write = {.fh = kFh,
                         .offset = kOffset,
                         .size = static_cast<uint32_t>(kWritten.size()),
                         .write_flags = FUSE_WRITE_CACHE,
                         .lock_owner = kLockOwner,
                         .flags = kOpenFlags};
  fuse_setxattr_in setxattr = {
      .size = static_cast<uint32_t>(kXattrValue.size()), .flags = kXattrFlags};
  fuse_copy_file_range_in copy = {.fh_in = kFh,
                                  .off_in = kOffset,
                                  .nodeid_out = kOtherNode,
                                  .fh_out = kOtherFh,
                                  .off_out = kSize,
                                  .len = kAboveTheClamp,
                                  .flags = kCopyFlags};
  fuse_batch_forget_in batch = {.count = 2};
  fuse_forget_one one = {.nodeid = kNode, .nlookup = kNlookup};
  fuse_forget_one two = {.nodeid = kOtherNode, .nlookup = kNlookup + 1};
  fuse_ioctl_in ioctl = {.fh = kFh,
                         .flags = FUSE_IOCTL_DIR,
                         .cmd = kIoctlCmd,
                         .arg = kIoctlArg,
                         .in_size = static_cast<uint32_t>(kIoctlIn.size()),
                         .out_size = kSize};
  return {
      {"lookup", Message(FUSE_LOOKUP, kNode, Name("a"))},
      // A name beyond NAME_MAX, which libfuse takes whole (strlen).
      {"lookup_long_name",
       Message(FUSE_LOOKUP, kNode, Name(std::string(kLongName, 'n')))},
      {"forget",
       Message(FUSE_FORGET, kNode, Raw(fuse_forget_in{.nlookup = kNlookup}))},
      {"batch_forget",
       Message(FUSE_BATCH_FORGET, 0, Raw(batch) + Raw(one) + Raw(two))},
      {"getattr", Message(FUSE_GETATTR, kNode, Raw(fuse_getattr_in{}))},
      {"getattr_fh",
       Message(
           FUSE_GETATTR, kNode,
           Raw(fuse_getattr_in{.getattr_flags = FUSE_GETATTR_FH, .fh = kFh}))},
      {"setattr",
       Message(FUSE_SETATTR, kNode,
               Raw(Setattr(FATTR_MODE | FATTR_SIZE | FATTR_MTIME_NOW |
                           FATTR_LOCKOWNER | FATTR_KILL_SUIDGID)))},
      {"setattr_fh",
       Message(FUSE_SETATTR, kNode,
               Raw(Setattr(FATTR_FH | FATTR_UID | FATTR_GID | FATTR_ATIME |
                           FATTR_MTIME | FATTR_ATIME_NOW | FATTR_CTIME)))},
      {"readlink", Message(FUSE_READLINK, kNode, "")},
      {"symlink",
       Message(FUSE_SYMLINK, kNode, Name("link") + Name("../target"))},
      {"mknod", Message(FUSE_MKNOD, kNode,
                        Raw(fuse_mknod_in{
                            .mode = kMode, .rdev = kRdev, .umask = kUmask}) +
                            Name("p"))},
      {"mkdir",
       Message(FUSE_MKDIR, kNode,
               Raw(fuse_mkdir_in{.mode = kMode, .umask = kUmask}) + Name("d"))},
      {"unlink", Message(FUSE_UNLINK, kNode, Name("u"))},
      {"rmdir", Message(FUSE_RMDIR, kNode, Name("r"))},
      {"rename", Message(FUSE_RENAME, kNode,
                         Raw(fuse_rename_in{.newdir = kOtherNode}) +
                             Name("old") + Name("new"))},
      {"rename2",
       Message(FUSE_RENAME2, kNode,
               Raw(fuse_rename2_in{.newdir = kOtherNode, .flags = kFlags}) +
                   Name("old") + Name("new"))},
      {"link", Message(FUSE_LINK, kNode,
                       Raw(fuse_link_in{.oldnodeid = kOtherNode}) + Name("l"))},
      {"open",
       Message(FUSE_OPEN, kNode, Raw(fuse_open_in{.flags = kOpenFlags}))},
      {"read", Message(FUSE_READ, kNode, Raw(read))},
      {"write", Message(FUSE_WRITE, kNode, absl::StrCat(Raw(write), kWritten))},
      {"statfs", Message(FUSE_STATFS, kNode, "")},
      {"release", Message(FUSE_RELEASE, kNode, Raw(release))},
      {"fsync", Message(FUSE_FSYNC, kNode, Raw(fsync))},
      {"setxattr",
       Message(FUSE_SETXATTR, kNode,
               Raw(setxattr).substr(0, FUSE_COMPAT_SETXATTR_IN_SIZE) +
                   Name("user.v") + std::string(kXattrValue))},
      {"getxattr",
       Message(FUSE_GETXATTR, kNode,
               Raw(fuse_getxattr_in{.size = kSize}) + Name("user.g"))},
      {"listxattr",
       Message(FUSE_LISTXATTR, kNode, Raw(fuse_getxattr_in{.size = kSize}))},
      {"removexattr", Message(FUSE_REMOVEXATTR, kNode, Name("user.r"))},
      {"flush",
       Message(FUSE_FLUSH, kNode,
               Raw(fuse_flush_in{.fh = kFh, .lock_owner = kLockOwner}))},
      {"opendir",
       Message(FUSE_OPENDIR, kNode, Raw(fuse_open_in{.flags = kOpenFlags}))},
      {"readdir", Message(FUSE_READDIR, kNode, Raw(read))},
      {"releasedir", Message(FUSE_RELEASEDIR, kNode, Raw(release))},
      {"fsyncdir", Message(FUSE_FSYNCDIR, kNode, Raw(fsync))},
      {"access",
       Message(FUSE_ACCESS, kNode, Raw(fuse_access_in{.mask = kFlags}))},
      {"create", Message(FUSE_CREATE, kNode, Raw(create) + Name("c"))},
      {"ioctl", Message(FUSE_IOCTL, kNode, absl::StrCat(Raw(ioctl), kIoctlIn))},
      {"fallocate", Message(FUSE_FALLOCATE, kNode,
                            Raw(fuse_fallocate_in{.fh = kFh,
                                                  .offset = kOffset,
                                                  .length = kSize,
                                                  .mode = kFlags}))},
      {"readdirplus", Message(FUSE_READDIRPLUS, kNode, Raw(read))},
      {"lseek", Message(FUSE_LSEEK, kNode,
                        Raw(fuse_lseek_in{
                            .fh = kFh, .offset = kOffset, .whence = kFlags}))},
      {"copy_file_range", Message(FUSE_COPY_FILE_RANGE, kNode, Raw(copy))},
      {"copy_file_range_64",
       Message(FUSE_COPY_FILE_RANGE_64, kNode, Raw(copy))},
      {"tmpfile", Message(FUSE_TMPFILE, kNode, Raw(create) + Name("/"))},
      // A valid bit no FATTR_* names that libfuse passes on (its own
      // FUSE_SET_ATTR_KILL_SGID; lib/fuse_lowlevel.c:_do_setattr).
      {"setattr_kill_sgid",
       Message(FUSE_SETATTR, kNode,
               Raw(Setattr(FATTR_MODE | FUSE_SET_ATTR_KILL_SGID)))},
      // A request whose arguments end with its opcode header (or that has
      // none), with a longer header than the protocol's, as a later kernel
      // grows one at its end; libfuse reads its prefix. One per struct.
      {"forget_longer",
       Message(FUSE_FORGET, kNode,
               Longer(Raw(fuse_forget_in{.nlookup = kNlookup})))},
      {"getattr_longer",
       Message(FUSE_GETATTR, kNode,
               Longer(Raw(fuse_getattr_in{.getattr_flags = FUSE_GETATTR_FH,
                                          .fh = kFh})))},
      {"setattr_longer",
       Message(FUSE_SETATTR, kNode, Longer(Raw(Setattr(FATTR_SIZE))))},
      {"readlink_longer", Message(FUSE_READLINK, kNode, Longer(""))},
      {"open_longer", Message(FUSE_OPEN, kNode,
                              Longer(Raw(fuse_open_in{.flags = kOpenFlags})))},
      {"read_longer", Message(FUSE_READ, kNode, Longer(Raw(read)))},
      {"release_longer", Message(FUSE_RELEASE, kNode, Longer(Raw(release)))},
      {"fsync_longer", Message(FUSE_FSYNC, kNode, Longer(Raw(fsync)))},
      {"flush_longer", Message(FUSE_FLUSH, kNode,
                               Longer(Raw(fuse_flush_in{
                                   .fh = kFh, .lock_owner = kLockOwner})))},
      {"access_longer", Message(FUSE_ACCESS, kNode,
                                Longer(Raw(fuse_access_in{.mask = kFlags})))},
      {"listxattr_longer",
       Message(FUSE_LISTXATTR, kNode,
               Longer(Raw(fuse_getxattr_in{.size = kSize})))},
      {"fallocate_longer",
       Message(FUSE_FALLOCATE, kNode,
               Longer(Raw(fuse_fallocate_in{.fh = kFh,
                                            .offset = kOffset,
                                            .length = kSize,
                                            .mode = kFlags})))},
      {"lseek_longer",
       Message(FUSE_LSEEK, kNode,
               Longer(Raw(fuse_lseek_in{
                   .fh = kFh, .offset = kOffset, .whence = kFlags})))},
      {"copy_file_range_longer",
       Message(FUSE_COPY_FILE_RANGE_64, kNode, Longer(Raw(copy)))},
      // Last: libfuse serves nothing after DESTROY.
      {"destroy", Message(FUSE_DESTROY, 0, "")},
  };
}

absl::StatusOr<std::vector<DecodeCase>> LibfuseDecodingsOf(
    const InitCase &init) {
  Capture capture;
  ASSIGN_OR_RETURN(struct fuse_session * se,
                   Session(capture, init, RecordingOps()));
  absl::Cleanup destroy = [se] { fuse_session_destroy(se); };
  std::vector<DecodeCase> cases;
  for (auto &[name, message] : DecodeMessages()) {
    size_t before = capture.records.size();
    Process(se, message);
    if (capture.records.size() != before + 1) {
      return InternalErrorBuilder()
             << name << ": libfuse called no op of dcfs's";
    }
    cases.push_back({.name = name,
                     .message = std::move(message),
                     .libfuse = capture.records.back()});
  }
  return cases;
}

// What a lifecycle session writes, and how many times its destroy ran.
struct LifecycleCapture {
  std::vector<std::string> written;
  int destroys = 0;
};

LifecycleCapture &LifecycleOf(void *userdata) {
  return *static_cast<LifecycleCapture *>(userdata);
}

ssize_t LifecycleWritev(int /*fd*/, struct iovec *iov, int count,
                        void *userdata) {
  std::string message;
  ssize_t total = 0;
  for (const struct iovec &part : std::span(iov, static_cast<size_t>(count))) {
    message.append(static_cast<const char *>(part.iov_base), part.iov_len);
    total += static_cast<ssize_t>(part.iov_len);
  }
  LifecycleOf(userdata).written.push_back(std::move(message));
  return total;
}

// Accepts the offer as it is: the lifecycle compares which INITs are
// answered, not what an answer grants.
void AcceptInit(void * /*userdata*/, struct fuse_conn_info * /*conn*/) {}

void CountDestroy(void *userdata) { ++LifecycleOf(userdata).destroys; }

void AnswerEnoent(fuse_req_t req, fuse_ino_t /*ino*/,
                  struct fuse_file_info * /*fi*/) {
  fuse_reply_err(req, ENOENT);
}

// A libfuse session of `ops` writing into `capture`, its INIT not yet
// received.
absl::StatusOr<struct fuse_session *> LifecycleSession(
    LifecycleCapture &capture, const struct fuse_lowlevel_ops &ops) {
  struct fuse_args args = FUSE_ARGS_INIT(0, nullptr);
  absl::Cleanup free_args = [&args] { fuse_opt_free_args(&args); };
  if (fuse_opt_add_arg(&args, "fuse_wire_libfuse") != 0) {
    return InternalErrorBuilder() << "fuse_opt_add_arg";
  }
  struct fuse_session *se =
      fuse_session_new(&args, &ops, sizeof(ops), &capture);
  if (se == nullptr) return InternalErrorBuilder() << "fuse_session_new";
  absl::Cleanup destroy = [se] { fuse_session_destroy(se); };
  struct fuse_custom_io io = {.writev = LifecycleWritev, .read = NoRead};
  ASSIGN_OR_RETURN(int null, ReleasedDevNull());
  if (fuse_session_custom_io(se, &io, sizeof(io), null) != 0) {
    return InternalErrorBuilder() << "fuse_session_custom_io";
  }
  std::move(destroy).Cancel();
  return se;
}

// `message` with its header's unique set to `unique`.
std::string WithUnique(std::string message, uint64_t unique) {
  std::memcpy(message.data() + offsetof(fuse_in_header, unique), &unique,
              sizeof(unique));
  return message;
}

}  // namespace

absl::StatusOr<std::string> LifecycleRequest(LifecycleMessage message,
                                             uint64_t unique) {
  if (message == LifecycleMessage::kDestroy) {
    return WithUnique(Message(FUSE_DESTROY, 0, ""), unique);
  }
  if (message == LifecycleMessage::kOther) {
    return WithUnique(
        Message(FUSE_GETATTR, FUSE_ROOT_ID, Raw(fuse_getattr_in{})), unique);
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
  return WithUnique(Message(FUSE_INIT, 0, Raw(in)), unique);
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

absl::StatusOr<LifecycleOutcome> LibfuseLifecycle(
    std::span<const LifecycleMessage> sequence) {
  struct fuse_lowlevel_ops ops = {};
  ops.init = AcceptInit;
  ops.destroy = CountDestroy;
  ops.getattr = AnswerEnoent;
  LifecycleCapture capture;
  ASSIGN_OR_RETURN(struct fuse_session * se, LifecycleSession(capture, ops));
  LifecycleOutcome outcome;
  uint64_t unique = 0;
  for (LifecycleMessage message : sequence) {
    unique += kLifecycleUniqueStep;
    absl::StatusOr<std::string> request = LifecycleRequest(message, unique);
    if (!request.ok()) {
      fuse_session_destroy(se);
      return request.status();
    }
    size_t before = capture.written.size();
    Process(se, *std::move(request));
    outcome.replies.push_back(
        ReplyErrors(std::span(capture.written).subspan(before)));
  }
  fuse_session_destroy(se);
  outcome.destroys = capture.destroys;
  return outcome;
}

absl::StatusOr<GoldenSet> LibfuseEncodings() {
  std::vector<InitCase> inits = InitCases();
  if (inits.empty()) return InternalErrorBuilder() << "no INIT case";
  // The replies and notifications do not depend on the offer from protocol
  // 7.41 on; the newest kernel's is used.
  const InitCase &newest = inits.back();
  GoldenSet goldens;
  RETURN_IF_ERROR(AddReplies(goldens, newest));
  AddDirents(goldens);
  RETURN_IF_ERROR(AddInvalInodes(goldens, newest));
  RETURN_IF_ERROR(AddInits(goldens));
  return goldens;
}

absl::StatusOr<std::vector<DecodeCase>> LibfuseDecodings() {
  std::vector<InitCase> inits = InitCases();
  if (inits.empty()) return InternalErrorBuilder() << "no INIT case";
  return LibfuseDecodingsOf(inits.back());
}

}  // namespace dcfs
