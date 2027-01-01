// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/nfs_facts_fixture.h"

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/limits.h>
#include <linux/stat.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_facts_nfs.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {

NfsFactsTest::~NfsFactsTest() = default;

void NfsStackEnvironment::SetUp() { NfsFactsTest::StartStack(); }
void NfsStackEnvironment::TearDown() { NfsFactsTest::StopStack(); }

std::string NeedFor(int flags) {
  if (flags == O_PATH) return std::string(kNeedForHiddenNames);
  return absl::StrCat(kNeedForHiddenNames, " ", kNeedForAnOpenFile);
}

absl::StatusOr<OpCounts> MountOps(std::string_view mount_point) {
  ASSIGN_OR_RETURN(std::vector<std::string> block, MountBlock(mount_point));
  OpCounts counts;
  bool in_ops = false;
  for (const std::string &line : block) {
    std::string_view stripped = absl::StripAsciiWhitespace(line);
    if (stripped == "per-op statistics") {
      in_ops = true;
      continue;
    }
    if (!in_ops) continue;
    std::vector<std::string_view> words =
        absl::StrSplit(stripped, ' ', absl::SkipEmpty());
    uint64_t calls = 0;
    if (words.size() >= 2 && absl::EndsWith(words[0], ":") &&
        absl::SimpleAtoi(words[1], &calls)) {
      counts[std::string(words[0].substr(0, words[0].size() - 1))] = calls;
    }
  }
  return counts;
}

uint64_t CallsOf(const OpCounts &counts, std::string_view op) {
  auto it = counts.find(op);
  return it == counts.end() ? 0 : it->second;
}

OpCounts Delta(const OpCounts &before, const OpCounts &after) {
  OpCounts delta;
  for (const auto &[op, calls] : after) {
    uint64_t was = CallsOf(before, op);
    if (calls != was && op != "SEQUENCE") delta[op] = calls - was;
  }
  return delta;
}

std::string Describe(const OpCounts &counts) {
  std::vector<std::string> parts;
  for (const auto &[op, calls] : counts) {
    parts.push_back(absl::StrCat(op, "+", calls));
  }
  return absl::StrJoin(parts, " ");
}

std::string Describe(const absl::Status &status) {
  if (status.ok()) return "OK";
  switch (StatusToErrno(status)) {
    case ESTALE:
      return "ESTALE";
    case ENOENT:
      return "ENOENT";
    case EACCES:
      return "EACCES";
    case EPERM:
      return "EPERM";
    case EIO:
      return "EIO";
    case ENOSPC:
      return "ENOSPC";
    case EDQUOT:
      return "EDQUOT";
    case EINVAL:
      return "EINVAL";
    case EOPNOTSUPP:
      return "EOPNOTSUPP";
    case ENODATA:
      return "ENODATA";
    case ENOTEMPTY:
      return "ENOTEMPTY";
    case ENODEV:
      return "ENODEV";
    case EISDIR:
      return "EISDIR";
    case EBADF:
      return "EBADF";
    case EBUSY:
      return "EBUSY";
    case EOVERFLOW:
      return "EOVERFLOW";
    case EROFS:
      return "EROFS";
    default:
      return absl::StrCat("errno ", StatusToErrno(status));
  }
}

void Fact(std::string_view name, std::string_view value) {
  LOG(INFO) << "FACT " << name << " " << value;
}

void Pin(std::string_view name, std::string_view got, std::string_view want) {
  Fact(name, got);
  EXPECT_EQ(got, want) << name;
}

absl::StatusOr<struct statx> Fresh(std::string_view path) {
  return BackingStatx(DirFd::Cwd(), path, kForce | AT_SYMLINK_NOFOLLOW, kMask);
}

absl::StatusOr<struct statx> Fresh(const FileDescriptor &fd) {
  return BackingStatx(fd, "", kForce | AT_EMPTY_PATH, kMask);
}

std::string Times(const struct statx &sx) {
  return absl::StrCat(sx.stx_mtime.tv_sec, ".", sx.stx_mtime.tv_nsec, " ",
                      sx.stx_ctime.tv_sec, ".", sx.stx_ctime.tv_nsec);
}

absl::Status ReadOneByte(const FileDescriptor &fd) {
  char byte = 0;
  return BackingPread(fd, &byte, 1, 0).status();
}

absl::Status ReopenAndRead(const FileDescriptor &fd) {
  ASSIGN_OR_RETURN(FileDescriptor again,
                   BackingOpenat(DirFd::Cwd(), ProcFdPath(fd), O_RDONLY));
  return ReadOneByte(again);
}

absl::StatusOr<std::string> WhereIs(const FileDescriptor &fd) {
  std::string buffer(PATH_MAX, '\0');
  ASSIGN_OR_RETURN(size_t n, BackingReadlinkat(DirFd::Cwd(), ProcFdPath(fd),
                                               buffer.data(), buffer.size()));
  buffer.resize(n);
  return buffer;
}

absl::StatusOr<Names> SplitNames(std::string_view dir) {
  ASSIGN_OR_RETURN(std::vector<std::string> all, ListDirectory(dir));
  Names names;
  for (std::string &name : all) {
    (absl::StartsWith(name, ".nfs") ? names.silly : names.other)
        .push_back(std::move(name));
  }
  return names;
}

absl::Status MakeFiles(std::string_view dir,
                       std::initializer_list<std::string_view> names) {
  RETURN_IF_ERROR(Mkdir(dir));
  for (std::string_view name : names) {
    RETURN_IF_ERROR(WriteFile(absl::StrCat(dir, "/", name), "hello"));
  }
  return absl::OkStatus();
}

absl::StatusOr<OpCounts> Measure(const std::string &nfs,
                                 absl::FunctionRef<absl::Status()> action) {
  ASSIGN_OR_RETURN(OpCounts before, MountOps(nfs));
  RETURN_IF_ERROR(action());
  ASSIGN_OR_RETURN(OpCounts after, MountOps(nfs));
  return Delta(before, after);
}

absl::Status Settle(std::string_view dir) {
  absl::Status result = BackingUnlinkat(DirFd::Cwd(), dir, AT_REMOVEDIR);
  if (StatusToErrno(result) == ENOTEMPTY) return absl::OkStatus();
  return InternalErrorBuilder()
         << "rmdir of " << dir << " gave " << Describe(result);
}

absl::StatusOr<std::string> Listing(std::string_view dir) {
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(dir));
  for (std::string &name : names) {
    if (absl::StartsWith(name, ".nfs")) name = ".nfs*";
  }
  return absl::StrJoin(names, ",");
}

absl::StatusOr<std::string> Contents(std::string_view path) {
  absl::StatusOr<std::string> text = ReadFileToString(path);
  if (!text.ok()) return Describe(text.status());
  return *std::move(text);
}

absl::StatusOr<std::string> NfsFactsTest::OpenByHandleWithNothingCached(
    NfsClientVersion version, std::string_view options, std::string_view tag,
    std::vector<Held> &held) {
  ASSIGN_OR_RETURN(std::string warm, MountExport(version, options));
  std::vector<Handle> handles;
  for (const Held &h : held) {
    std::string path = absl::StrCat(warm, "/", h.name);
    RETURN_IF_ERROR(WriteFile(path, "hello"));
    ASSIGN_OR_RETURN(Handle handle, Handle::Of(path));
    handles.push_back(std::move(handle));
  }
  ASSIGN_OR_RETURN(std::string cold, Remount(version, options));
  ASSIGN_OR_RETURN(FileDescriptor mount_fd,
                   BackingOpenat(DirFd::Cwd(), cold, O_RDONLY | O_DIRECTORY));
  for (size_t i = 0; i < held.size(); ++i) {
    ASSIGN_OR_RETURN(OpCounts before, MountOps(cold));
    ASSIGN_OR_RETURN(held[i].fd, handles[i].Open(mount_fd, held[i].flags));
    ASSIGN_OR_RETURN(OpCounts after, MountOps(cold));
    EXPECT_GE(CallsOf(Delta(before, after), "GETATTR"), 1u)
        << held[i].name << " " << Describe(Delta(before, after));
    ASSIGN_OR_RETURN(std::string where, WhereIs(held[i].fd));
    Pin(absl::StrCat("m6.", tag, ".", held[i].name, ".link_of_the_open"), where,
        "/");
  }
  return cold;
}

absl::Status UnlinkBesideNamelessDentry(const std::string &nfs,
                                        std::string_view version, Held &held) {
  std::string path = absl::StrCat(nfs, "/", held.name);
  ASSIGN_OR_RETURN(uint64_t silly_before, SillyRenames(nfs));
  ASSIGN_OR_RETURN(OpCounts delta, Measure(nfs, [&] {
                     return BackingUnlinkat(DirFd::Cwd(), path, 0);
                   }));
  ASSIGN_OR_RETURN(uint64_t silly_after, SillyRenames(nfs));
  // The client's own count says the same: no silly rename was made.
  Pin(absl::StrCat("silly.", version, ".", held.name, ".nameless_unlink"),
      absl::StrCat("+", silly_after - silly_before), "+0");
  Fact(absl::StrCat("m6.", version, ".", held.name, ".unlink_ops"),
       Describe(delta));
  EXPECT_EQ(CallsOf(delta, "REMOVE"), 1u) << held.name;
  EXPECT_EQ(CallsOf(delta, "RENAME"), 0u) << held.name;
  // The name is gone and no .nfs name stands in its place.
  ASSIGN_OR_RETURN(std::string listed, Listing(nfs));
  std::vector<std::string_view> names = absl::StrSplit(listed, ',');
  EXPECT_FALSE(absl::c_linear_search(names, held.name)) << listed;
  EXPECT_FALSE(absl::StrContains(listed, ".nfs")) << listed;
  return absl::OkStatus();
}

void PinHeldAfterUnlink(const Held &held, std::string_view version,
                        std::string_view when, bool alive) {
  std::string prefix = absl::StrCat("m6.", version, ".", held.name, ".", when);
  absl::StatusOr<struct statx> sx = Fresh(held.fd);
  Pin(absl::StrCat(prefix, ".statx"),
      sx.ok() ? absl::StrCat("OK nlink=", sx->stx_nlink) : Describe(sx),
      alive ? "OK nlink=0" : "ESTALE");
  Pin(absl::StrCat(prefix, ".reopen_read"), Describe(ReopenAndRead(held.fd)),
      "ESTALE");
  if (held.flags != O_PATH) {
    Pin(absl::StrCat(prefix, ".read"), Describe(ReadOneByte(held.fd)),
        alive ? "OK" : "ESTALE");
  }
}

}  // namespace dcfs
