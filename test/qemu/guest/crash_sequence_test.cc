// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/crash_sequence_test.h"

#include <fcntl.h>
#include <sys/types.h>

#include <string>
#include <string_view>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "test/qemu/guest/fault_disk.h"
#include "test/qemu/guest/faulty_disks_test.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

absl::Status Append(std::string_view path) {
  constexpr mode_t kMode = 0644;
  constexpr std::string_view kMore = "more\n";
  ASSIGN_OR_RETURN(
      FileDescriptor file,
      BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_APPEND | O_CREAT, kMode));
  RETURN_IF_ERROR(BackingWrite(file, kMore.data(), kMore.size()).status());
  return file.Close();
}

}  // namespace

std::string_view NameOf(Operation operation) {
  switch (operation) {
    case Operation::kCreate:
      return "create";
    case Operation::kMkdir:
      return "mkdir";
    case Operation::kUnlink:
      return "unlink";
    case Operation::kRename:
      return "rename";
    case Operation::kReplace:
      return "replace";
    case Operation::kLink:
      return "link";
    case Operation::kMoveIntoDir:
      return "move into a directory";
    case Operation::kChmod:
      return "chmod";
    case Operation::kAppend:
      return "append";
  }
  LOG(FATAL) << "no such operation";
}

void CrashSequenceTest::SetUp() { FaultyDisksTest::SetUp(); }

void CrashSequenceTest::Begin() {
  if (mount_ != nullptr) {
    ASSERT_THAT(mount_->Crash(), IsOk());
    mount_.reset();
  }
  RemoveAll(Backing("/t"));
  for (std::string_view suffix : {"", "-wal", "-shm"}) {
    RemoveAll(absl::StrCat(kFaultyCache, "/", name_, ".db", suffix));
  }
  for (std::string_view directory : {"/t", "/t/e", "/t/z"}) {
    ASSERT_THAT(Mkdir(Backing(directory)), IsOk());
  }
  // Of different lengths.
  ASSERT_THAT(WriteFile(Backing("/t/a"), "aaaa\n"), IsOk());
  ASSERT_THAT(WriteFile(Backing("/t/b"), "bbbbbbb\n"), IsOk());
  ASSERT_THAT(WriteFile(Backing("/t/e/x"), "xxxx\n"), IsOk());
  syscalls::sync();
  ASSERT_THAT(Start(), IsOk());
  for (std::string_view directory : {"/t", "/t/e", "/t/z"}) {
    ASSERT_THAT(ListDirectory(Served(directory)), IsOk());
  }
}

absl::Status CrashSequenceTest::Apply(Operation operation) {
  constexpr mode_t kChangedMode = 0600;
  std::string a = Served("/t/a");
  switch (operation) {
    case Operation::kCreate:
      return WriteFile(Served("/t/n"));
    case Operation::kMkdir:
      return Mkdir(Served("/t/m"));
    case Operation::kUnlink:
      return BackingUnlinkat(DirFd::kCwd, a, 0);
    case Operation::kRename:
      return syscalls::rename(a, Served("/t/r"));
    case Operation::kReplace:
      return syscalls::rename(a, Served("/t/b"));
    case Operation::kLink:
      return BackingLinkat(DirFd::kCwd, a, DirFd::kCwd, Served("/t/l"), 0);
    case Operation::kMoveIntoDir:
      return syscalls::rename(a, Served("/t/e/a"));
    case Operation::kChmod:
      return BackingFchmodat(DirFd::kCwd, a, kChangedMode, 0);
    case Operation::kAppend:
      return Append(a);
  }
  LOG(FATAL) << "no such operation";
}

void CrashSequenceTest::CutAndRestart() {
  ASSERT_THAT(backing_disk_->DropWrites(), IsOk());
  ASSERT_THAT(cache_disk_->DropWrites(), IsOk());
  ASSERT_THAT(mount_->Crash(), IsOk());
  ASSERT_THAT(HealAndStart(), IsOk());
}

}  // namespace dcfs
