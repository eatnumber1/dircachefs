// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The loopback file system serves its source: what is done to the mount is
// done to the source, and what changes in the source shows in the mount.

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/falloc.h>
#include <sys/mman.h>
#include <sys/mount.h>  // IWYU pragma: keep (MNT_DETACH)
#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <algorithm>
#include <array>
#include <bit>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "examples/loopback/source_handles.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_mount.h"
#include "test/qemu/spawn.h"

namespace loopback {
namespace {

namespace syscalls = ::dcfs::syscalls;
using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::dcfs::DaemonMount;
using ::dcfs::FileDescriptor;
using ::dcfs::ReadFileToString;
using ::dcfs::WriteFile;

class LoopbackTest : public testing::Test {
 protected:
  void SetUp() override {
    source_ = absl::StrCat(dcfs::TestTmp(), "/", TestName(), ".source");
    mount_ = absl::StrCat(dcfs::TestTmp(), "/", TestName(), ".mount");
    ASSERT_THAT(dcfs::Mkdir(source_), IsOk());
    ASSERT_THAT(dcfs::Mkdir(mount_), IsOk());
    ASSERT_OK_AND_ASSIGN(daemon_, Start());
  }

  // The daemon must have served to the end and end well.
  void TearDown() override {
    if (daemon_ != nullptr) EXPECT_THAT(daemon_->Unmount(), IsOk());
  }

  std::string Source(std::string_view name) const {
    return absl::StrCat(source_, "/", name);
  }
  std::string Mount(std::string_view name) const {
    return absl::StrCat(mount_, "/", name);
  }
  absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull> Start() const {
    return DaemonMount::Start({.program = "/test/data/loopback",
                               .argv = {"loopback", source_, mount_},
                               .type = "fuse.loopback",
                               .mountpoint = mount_});
  }
  // A new daemon on a new mount: neither it nor the kernel knows a file.
  void Restart() {
    ASSERT_THAT(daemon_->Unmount(), IsOk());
    ASSERT_OK_AND_ASSIGN(daemon_, Start());
  }
  // The daemon, for a test that ends it itself.
  std::unique_ptr<DaemonMount> absl_nullable TakeDaemon() {
    return std::move(daemon_);
  }

 private:
  static std::string TestName() {
    return testing::UnitTest::GetInstance()->current_test_info()->name();
  }

  std::string source_;
  std::string mount_;
  std::unique_ptr<DaemonMount> absl_nullable daemon_;
};

TEST_F(LoopbackTest, AFileWrittenThroughTheMountIsInTheSource) {
  ASSERT_THAT(WriteFile(Mount("file"), "written"), IsOk());
  EXPECT_THAT(ReadFileToString(Source("file")), IsOkAndHolds("written"));
  EXPECT_THAT(ReadFileToString(Mount("file")), IsOkAndHolds("written"));
}

TEST_F(LoopbackTest, AChangeOfTheSourceShowsAtOnce) {
  ASSERT_THAT(WriteFile(Source("file"), "before"), IsOk());
  ASSERT_THAT(ReadFileToString(Mount("file")), IsOkAndHolds("before"));
  ASSERT_THAT(WriteFile(Source("file"), "a longer text"), IsOk());
  EXPECT_THAT(ReadFileToString(Mount("file")), IsOkAndHolds("a longer text"));
  ASSERT_THAT(syscalls::unlink(Source("file")), IsOk());
  EXPECT_THAT(syscalls::stat(Mount("file")),
              StatusIs(absl::StatusCode::kNotFound));
}

// More bytes than one READ or WRITE request carries.
TEST_F(LoopbackTest, ALargeFileKeepsEveryByte) {
  constexpr size_t kLines = 300'000;
  std::string text;
  for (size_t i = 0; i < kLines; ++i) absl::StrAppend(&text, i, "\n");
  ASSERT_THAT(WriteFile(Mount("file"), text), IsOk());
  EXPECT_THAT(ReadFileToString(Source("file")), IsOkAndHolds(text));
  EXPECT_THAT(ReadFileToString(Mount("file")), IsOkAndHolds(text));
}

// More entries than one READDIR reply carries, with names of a length at which
// a reply holds fewer of them than one getdents64 of the same size returns
// (24 bytes and the name against 20, each rounded up to 8): the next reply
// must start at the first one left out.
TEST_F(LoopbackTest, ALargeDirectoryListsEveryName) {
  constexpr int kFiles = 500;
  constexpr size_t kPadding = 198;  // and 3 digits: 201 bytes
  ASSERT_THAT(dcfs::Mkdir(Mount("dir")), IsOk());
  for (int i = 0; i < kFiles; ++i) {
    ASSERT_THAT(WriteFile(Mount(absl::StrFormat(
                    "dir/%s%03d", std::string(kPadding, 'n'), i))),
                IsOk());
  }
  EXPECT_THAT(dcfs::CompareTrees(Source("dir"), Mount("dir")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       dcfs::ListDirectory(Mount("dir")));
  EXPECT_EQ(names.size(), kFiles);
}

// More files than the guest lets a process hold open (1024, or 4096 if it
// asks): the kernel remembers them all.
TEST_F(LoopbackTest, AsManyFilesAsTheKernelRemembersAreServed) {
  constexpr int kFiles = 5000;
  for (int i = 0; i < kFiles; ++i) {
    ASSERT_THAT(WriteFile(Mount(absl::StrCat(i)), ""), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> names,
                       dcfs::ListDirectory(Mount("")));
  EXPECT_EQ(names.size(), kFiles);
}

TEST_F(LoopbackTest, NamesMoveAndGo) {
  ASSERT_THAT(dcfs::Mkdir(Mount("dir")), IsOk());
  ASSERT_THAT(WriteFile(Mount("dir/old"), "kept"), IsOk());
  ASSERT_THAT(syscalls::rename(Mount("dir/old"), Mount("new")), IsOk());
  EXPECT_THAT(ReadFileToString(Source("new")), IsOkAndHolds("kept"));
  EXPECT_THAT(syscalls::rmdir(Mount("dir")), IsOk());
  EXPECT_THAT(syscalls::unlink(Mount("new")), IsOk());
  EXPECT_THAT(dcfs::ListDirectory(Source("")),
              IsOkAndHolds(testing::IsEmpty()));
}

TEST_F(LoopbackTest, AttributesAreTheSources) {
  ASSERT_THAT(WriteFile(Mount("file"), "0123456789"), IsOk());
  ASSERT_THAT(syscalls::chmod(Mount("file"), 0640), IsOk());
  ASSERT_THAT(syscalls::truncate(Mount("file"), 4), IsOk());
  constexpr timespec kTimes[] = {{.tv_sec = 1000, .tv_nsec = 1},
                                 {.tv_sec = 2000, .tv_nsec = 2}};
  ASSERT_THAT(syscalls::utimensat(dcfs::DirFd::kCwd, Mount("file"), kTimes, 0),
              IsOk());
  for (const std::string &path : {Source("file"), Mount("file")}) {
    SCOPED_TRACE(path);
    ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(path));
    EXPECT_EQ(st.st_mode, S_IFREG | 0640);
    EXPECT_EQ(st.st_size, 4);
    EXPECT_EQ(st.st_atim.tv_sec, 1000);
    EXPECT_EQ(st.st_mtim.tv_sec, 2000);
    EXPECT_EQ(st.st_mtim.tv_nsec, 2);
  }
}

// A user makes files of their own in a directory anyone can write, and is
// refused where the mode says so.
TEST_F(LoopbackTest, AUserOwnsWhatTheyMake) {
  ASSERT_THAT(dcfs::Mkdir(Mount("open")), IsOk());
  ASSERT_THAT(syscalls::chmod(Mount("open"), 0777), IsOk());
  dcfs::Identity alice = {
      .uid = dcfs::kAliceUid, .gid = dcfs::kAliceGid, .groups = {}};
  auto make_as_alice = [&](std::string_view name) {
    return dcfs::InChild(
               [&]() -> absl::StatusOr<std::string> {
                 absl::Status made = WriteFile(Mount(name), "hers");
                 if (!made.ok()) return made;
                 return "";
               },
               alice)
        .status();
  };
  EXPECT_THAT(make_as_alice("open/file"), IsOk());
  EXPECT_THAT(make_as_alice("file"),
              StatusIs(absl::StatusCode::kPermissionDenied));
  ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(Source("open/file")));
  EXPECT_EQ(st.st_uid, dcfs::kAliceUid);
  EXPECT_EQ(st.st_gid, dcfs::kAliceGid);
}

// A file that lost its name is still there for who has it open.
TEST_F(LoopbackTest, AnUnlinkedOpenFileStillReads) {
  constexpr std::string_view kText = "still here";
  ASSERT_THAT(WriteFile(Mount("file"), kText), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       syscalls::open(Mount("file"), O_RDONLY));
  ASSERT_THAT(syscalls::unlink(Mount("file")), IsOk());
  std::string text(kText.size(), '\0');
  EXPECT_THAT(syscalls::pread(file, text.data(), text.size(), 0),
              IsOkAndHolds(text.size()));
  EXPECT_EQ(text, kText);
}

TEST_F(LoopbackTest, LinksLeadWhereTheSourcesDo) {
  ASSERT_THAT(WriteFile(Mount("file"), "shared"), IsOk());
  ASSERT_THAT(syscalls::linkat(dcfs::DirFd::kCwd, Mount("file"),
                               dcfs::DirFd::kCwd, Mount("hard"), 0),
              IsOk());
  ASSERT_THAT(syscalls::symlinkat("file", dcfs::DirFd::kCwd, Mount("soft")),
              IsOk());
  EXPECT_THAT(ReadFileToString(Source("hard")), IsOkAndHolds("shared"));
  EXPECT_THAT(ReadFileToString(Mount("soft")), IsOkAndHolds("shared"));
  ASSERT_OK_AND_ASSIGN(struct stat file, syscalls::stat(Mount("file")));
  ASSERT_OK_AND_ASSIGN(struct stat hard, syscalls::stat(Mount("hard")));
  EXPECT_EQ(file.st_ino, hard.st_ino);
  EXPECT_EQ(hard.st_nlink, 2);
}

TEST_F(LoopbackTest, SpecialFilesKeepTheirKindAndDevice) {
  dev_t null_device = makedev(1, 3);
  ASSERT_THAT(syscalls::mknodat(dcfs::DirFd::kCwd, Mount("null"),
                                S_IFCHR | 0600, null_device),
              IsOk());
  ASSERT_THAT(
      syscalls::mknodat(dcfs::DirFd::kCwd, Mount("pipe"), S_IFIFO | 0600, 0),
      IsOk());
  for (const std::string &path : {Source("null"), Mount("null")}) {
    SCOPED_TRACE(path);
    ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(path));
    EXPECT_EQ(st.st_mode, S_IFCHR | 0600);
    EXPECT_EQ(st.st_rdev, null_device);
  }
  ASSERT_OK_AND_ASSIGN(struct stat pipe, syscalls::stat(Source("pipe")));
  EXPECT_EQ(pipe.st_mode, S_IFIFO | 0600);
}

TEST_F(LoopbackTest, ExtendedAttributesAreTheSources) {
  ASSERT_THAT(WriteFile(Mount("file"), ""), IsOk());
  constexpr std::array<uint8_t, 3> kValue = {'o', 'n', 'e'};
  ASSERT_THAT(syscalls::setxattr(Mount("file"), "user.name", kValue, 0),
              IsOk());
  for (const std::string &path : {Source("file"), Mount("file")}) {
    SCOPED_TRACE(path);
    // First the sizes, which a null buffer asks for.
    EXPECT_THAT(syscalls::getxattr(path, "user.name", nullptr, 0),
                IsOkAndHolds(kValue.size()));
    EXPECT_THAT(syscalls::listxattr(path, nullptr, 0),
                IsOkAndHolds(std::string_view("user.name").size() + 1));
    constexpr size_t kRoom = 32;
    std::array<uint8_t, kRoom> value = {};
    EXPECT_THAT(
        syscalls::getxattr(path, "user.name", value.data(), value.size()),
        IsOkAndHolds(kValue.size()));
    EXPECT_THAT(std::span(value).first(kValue.size()),
                testing::ElementsAreArray(kValue));
    std::string names(kRoom, '\0');
    ASSERT_OK_AND_ASSIGN(size_t size,
                         syscalls::listxattr(path, names.data(), names.size()));
    names.resize(size);
    EXPECT_EQ(names, std::string_view("user.name\0", 10));
  }
  ASSERT_THAT(syscalls::removexattr(Mount("file"), "user.name"), IsOk());
  EXPECT_THAT(syscalls::listxattr(Source("file"), nullptr, 0), IsOkAndHolds(0));
}

// 1 MiB of nothing after the text, and the source knows it for a hole.
TEST_F(LoopbackTest, HolesAreMadeAndFound) {
  constexpr off_t kEnd = off_t{1} << 20;
  ASSERT_THAT(WriteFile(Mount("file"), "text"), IsOk());
  ASSERT_THAT(syscalls::truncate(Mount("file"), kEnd), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       syscalls::open(Mount("file"), O_RDWR));
  // SEEK_HOLE comes from a header that only <stdio.h> would name.
  // NOLINTNEXTLINE(misc-include-cleaner)
  ASSERT_OK_AND_ASSIGN(off_t hole, syscalls::lseek(file, 0, SEEK_HOLE));
  EXPECT_LT(hole, kEnd);
  ASSERT_THAT(syscalls::fallocate(file, FALLOC_FL_KEEP_SIZE, 0, 2 * kEnd),
              IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::stat(Source("file")));
  EXPECT_EQ(st.st_size, kEnd);
  EXPECT_GE(st.st_blocks * 512, 2 * kEnd);
}

TEST_F(LoopbackTest, AFileWithoutANameCanGetOne) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       syscalls::open(Mount(""), O_TMPFILE | O_RDWR, 0600));
  ASSERT_THAT(syscalls::pwrite(file, "named", 5, 0), IsOkAndHolds(5));
  ASSERT_THAT(syscalls::linkat(file, "", dcfs::DirFd::kCwd, Mount("file"),
                               AT_EMPTY_PATH),
              IsOk());
  EXPECT_THAT(ReadFileToString(Source("file")), IsOkAndHolds("named"));
}

// The buffers that the daemon reads into and writes from are its own, and not
// aligned.
TEST_F(LoopbackTest, AnAlignedBlockIsReadAndWrittenDirectly) {
  constexpr size_t kBlock = 4096;
  alignas(kBlock) std::array<char, kBlock> written = {};
  written.fill('w');
  alignas(kBlock) std::array<char, kBlock> read = {};
  for (std::string_view how : {"created", "opened"}) {
    SCOPED_TRACE(how);
    int create = how == "created" ? O_CREAT | O_EXCL : 0;
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor file,
        syscalls::open(Mount("file"), O_RDWR | O_DIRECT | create, 0600));
    EXPECT_THAT(syscalls::pwrite(file, written.data(), kBlock, 0),
                IsOkAndHolds(kBlock));
    EXPECT_THAT(syscalls::pread(file, read.data(), kBlock, 0),
                IsOkAndHolds(kBlock));
    EXPECT_EQ(read, written);
  }
}

// The kernel says where each write goes, one through a mapping too, which an
// O_APPEND of the caller's file has no say in (open(2)).
TEST_F(LoopbackTest, AMappingOfAFileOpenedToAppendWritesInPlace) {
  ASSERT_THAT(WriteFile(Source("file"), "before"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       syscalls::open(Mount("file"), O_RDWR | O_APPEND));
  ASSERT_OK_AND_ASSIGN(
      void *mapped,
      syscalls::mmap(nullptr, 6, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0));
  absl::Cleanup unmap = [mapped] {
    EXPECT_THAT(syscalls::munmap(mapped, 6), IsOk());
  };
  std::ranges::copy(std::string_view("mapped"), static_cast<char *>(mapped));
  ASSERT_THAT(syscalls::msync(mapped, 6, MS_SYNC), IsOk());
  EXPECT_THAT(ReadFileToString(Source("file")), IsOkAndHolds("mapped"));
  ASSERT_THAT(syscalls::pwrite(file, "+end", 4, 0), IsOkAndHolds(4));
  EXPECT_THAT(ReadFileToString(Source("file")), IsOkAndHolds("mapped+end"));
}

TEST_F(LoopbackTest, ADirectoryIsSynchronized) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor directory,
                       syscalls::open(Mount(""), O_RDONLY | O_DIRECTORY));
  EXPECT_THAT(syscalls::fsync(directory), IsOk());
}

// Opens the object of `handle` on the mount that `directory` is of.
absl::StatusOr<FileDescriptor> OpenHandle(const FileHandle &handle,
                                          const std::string &directory,
                                          int flags = O_RDONLY) {
  ASSIGN_OR_RETURN(FileDescriptor mount,
                   syscalls::open(directory, O_RDONLY | O_DIRECTORY));
  return handle.Open(mount, flags);
}

TEST_F(LoopbackTest, AHandleOutlivesTheMountAndTheDaemon) {
  ASSERT_THAT(dcfs::Mkdir(Mount("one")), IsOk());
  ASSERT_THAT(dcfs::Mkdir(Mount("one/two")), IsOk());
  ASSERT_THAT(WriteFile(Mount("one/two/file"), "found"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileHandle file, FileHandle::Of(dcfs::DirFd::kCwd,
                                                       Mount("one/two/file")));
  ASSERT_OK_AND_ASSIGN(FileHandle directory,
                       FileHandle::Of(dcfs::DirFd::kCwd, Mount("one/two")));
  Restart();

  ASSERT_OK_AND_ASSIGN(FileDescriptor found, OpenHandle(file, Mount("")));
  EXPECT_THAT(ReadFileToString(dcfs::ProcFdPath(found)), IsOkAndHolds("found"));
  // The kernel asks what is above a directory, up to the root.
  ASSERT_OK_AND_ASSIGN(found, OpenHandle(directory, Mount("")));
  EXPECT_THAT(syscalls::readlink(dcfs::ProcFdPath(found)),
              IsOkAndHolds(Mount("one/two")));
}

TEST_F(LoopbackTest, AHandleOfADeletedFileOpensNothing) {
  ASSERT_THAT(WriteFile(Mount("file"), ""), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat deleted, syscalls::stat(Mount("file")));
  ASSERT_OK_AND_ASSIGN(FileHandle handle,
                       FileHandle::Of(dcfs::DirFd::kCwd, Mount("file")));
  Restart();
  ASSERT_THAT(syscalls::unlink(Source("file")), IsOk());
  EXPECT_EQ(dcfs::CarriedErrno(OpenHandle(handle, Mount("")).status()), ESTALE);
  // Nor the next file, which ext4 gives the same inode number.
  ASSERT_THAT(WriteFile(Source("next"), ""), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat next, syscalls::stat(Source("next")));
  ASSERT_EQ(next.st_ino, deleted.st_ino);
  EXPECT_EQ(dcfs::CarriedErrno(OpenHandle(handle, Mount("")).status()), ESTALE);
}

// A file system mounted below the source has no numbers that last, so a later
// daemon must not take a handle of an earlier one for another file.
TEST_F(LoopbackTest, AHandleOnAMountBelowTheSourceNamesNoOtherFileLater) {
  ASSERT_THAT(dcfs::Mkdir(Source("below")), IsOk());
  ASSERT_THAT(syscalls::mount("tmpfs", Source("below"), "tmpfs", 0, nullptr),
              IsOk());
  absl::Cleanup unmount = [&] {
    EXPECT_THAT(syscalls::umount2(Source("below"), MNT_DETACH), IsOk());
  };
  ASSERT_THAT(WriteFile(Source("below/first"), "first"), IsOk());
  ASSERT_THAT(WriteFile(Source("below/second"), "second"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileHandle first,
                       FileHandle::Of(dcfs::DirFd::kCwd, Mount("below/first")));
  Restart();

  // Both daemons were asked for `below` and then for one file. The descriptor
  // keeps the kernel's knowledge of the second.
  ASSERT_OK_AND_ASSIGN(FileDescriptor second,
                       syscalls::open(Mount("below/second"), O_RDONLY));
  EXPECT_EQ(dcfs::CarriedErrno(OpenHandle(first, Mount("")).status()), ESTALE);
}

// The directory above the source has a handle that anyone can make up.
TEST_F(LoopbackTest, AHandleOfADirectoryOutsideTheSourceOpensNothing) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor above,
                       syscalls::open(Source(".."), O_RDONLY | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct stat st, syscalls::fstat(above));
  ASSERT_OK_AND_ASSIGN(uint32_t generation, SourceHandles::Generation(above));
  // The kernel's handle of a FUSE file is the node id's high and low word and
  // the generation (Linux 6.18 fs/fuse/inode.c, fuse_encode_fh).
  struct Words {
    uint32_t node_high = 0;
    uint32_t node_low = 0;
    uint32_t generation = 0;
  };
  constexpr int kNodeAndGeneration = 0x81;  // FILEID_INO64_GEN
  auto bytes = std::bit_cast<std::array<uint8_t, sizeof(Words)>>(Words{
      .node_low = static_cast<uint32_t>(st.st_ino), .generation = generation});
  FileHandle handle = {.type = kNodeAndGeneration,
                       .bytes = {bytes.begin(), bytes.end()}};
  EXPECT_EQ(dcfs::CarriedErrno(
                OpenHandle(handle, Mount(""), O_RDONLY | O_DIRECTORY).status()),
            ESTALE);
}

TEST_F(LoopbackTest, ATerminationSignalTakesTheMountAway) {
  ASSERT_THAT(WriteFile(Mount("file"), "kept"), IsOk());
  std::unique_ptr<DaemonMount> daemon = TakeDaemon();
  ASSERT_OK_AND_ASSIGN(pid_t pid, daemon->Running());
  ASSERT_THAT(syscalls::kill(pid, SIGTERM), IsOk());
  EXPECT_THAT(daemon->Reap(), IsOkAndHolds(0));
  EXPECT_THAT(ReadFileToString(Mount("file")),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(ReadFileToString(Source("file")), IsOkAndHolds("kept"));
}

TEST_F(LoopbackTest, AnAbsentSourceIsRefusedByName) {
  std::string elsewhere = Source("elsewhere");
  ASSERT_THAT(dcfs::Mkdir(elsewhere), IsOk());
  EXPECT_THAT(
      DaemonMount::Start({.program = "/test/data/loopback",
                          .argv = {"loopback", Source("absent"), elsewhere},
                          .type = "fuse.loopback",
                          .mountpoint = elsewhere}),
      StatusIs(testing::_, testing::HasSubstr("absent")));
}

// The line of `mountpoint` in the mount table, in fstab(5)'s form.
absl::StatusOr<std::string> MountLine(std::string_view mountpoint) {
  ASSIGN_OR_RETURN(std::string table, ReadFileToString("/proc/self/mounts"));
  for (std::string_view line : absl::StrSplit(table, '\n')) {
    if (absl::StrContains(line, absl::StrCat(" ", mountpoint, " "))) {
      return std::string(line);
    }
  }
  return dcfs::NotFoundErrorBuilder() << "no mount at " << mountpoint;
}

// The program as mount(8) calls it. Spawn reads the output to its end, so a
// daemon that kept the stream would hang the test.
absl::StatusOr<dcfs::SpawnResult> MountHelper(std::vector<std::string> args) {
  args.insert(args.begin(), "mount.fuse.loopback");
  return dcfs::Spawn("/test/data/loopback", args);
}

TEST_F(LoopbackTest, TheMountHelperReturnsAndTheMountIsServed) {
  std::string mountpoint = Source("mountpoint");
  std::string served = Source("served");
  ASSERT_THAT(dcfs::Mkdir(mountpoint), IsOk());
  ASSERT_THAT(dcfs::Mkdir(served), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(served, "/file"), "served"), IsOk());

  ASSERT_OK_AND_ASSIGN(
      dcfs::SpawnResult result,
      MountHelper({"a_name", mountpoint, "-t", "fuse.loopback", "-o",
                   absl::StrCat("rw,noatime,source=", served), "-o",
                   "nosuid"}));
  ASSERT_EQ(result.wait_status, 0) << result.output;
  absl::Cleanup unmount = [&] {
    EXPECT_THAT(syscalls::umount2(mountpoint, 0), IsOk());
  };
  EXPECT_THAT(ReadFileToString(absl::StrCat(mountpoint, "/file")),
              IsOkAndHolds("served"));
  EXPECT_THAT(
      MountLine(mountpoint),
      IsOkAndHolds(testing::StartsWith(absl::StrCat(
          "a_name ", mountpoint, " fuse.loopback rw,nosuid,noatime,"))));

  // As mount(8) asks for it: with the options that the mount table shows.
  ASSERT_OK_AND_ASSIGN(
      result, MountHelper({"a_name", mountpoint, "-o",
                           "rw,nosuid,noatime,user_id=0,group_id=0,default_"
                           "permissions,allow_other,remount,ro"}));
  ASSERT_EQ(result.wait_status, 0) << result.output;
  EXPECT_THAT(WriteFile(absl::StrCat(mountpoint, "/new"), ""),
              StatusIs(testing::_, testing::HasSubstr("Read-only")));
}

TEST_F(LoopbackTest, TheMountHelperSaysWhatItCannotDo) {
  std::string mountpoint = Source("mountpoint");
  ASSERT_THAT(dcfs::Mkdir(mountpoint), IsOk());
  struct Refusal {
    std::vector<std::string> args;
    std::string_view message;
  };
  std::vector<Refusal> refusals = {
      {.args = {Source("absent"), mountpoint}, .message = "No such file"},
      {.args = {Source(""), mountpoint, "-o", "ro,quota"},
       .message = "no such option: quota"},
      {.args = {Source(""), mountpoint, "-f"},
       .message = "unknown argument -f"},
      {.args = {Source(""), mountpoint, "-o"},
       .message = "unknown argument -o"},
      {.args = {Source(""), "mountpoint"}, .message = "not absolute"},
      {.args = {mountpoint}, .message = "usage:"}};
  for (const auto &[args, message] : refusals) {
    ASSERT_OK_AND_ASSIGN(dcfs::SpawnResult result, MountHelper(args));
    EXPECT_NE(result.wait_status, 0);
    EXPECT_THAT(result.output, testing::HasSubstr(message));
  }
  EXPECT_THAT(MountLine(mountpoint), StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(LoopbackTest, TheProgramWithoutAMountPointSaysHowToCallIt) {
  std::vector<std::string> args = {"loopback", Source("")};
  ASSERT_OK_AND_ASSIGN(dcfs::SpawnResult result,
                       dcfs::Spawn("/test/data/loopback", args));
  EXPECT_NE(result.wait_status, 0);
  EXPECT_THAT(result.output, testing::HasSubstr("usage:"));
}

// A default ACL gives a new file its mode, and the umask has no say in it
// (acl(5), "Object creation and default ACLs"); without one the umask has.
TEST_F(LoopbackTest, ADefaultAclOverrulesTheUmask) {
  // The ACL of version 2: user::rw-, group::rw-, other::rw-.
  constexpr std::array<uint8_t, 28> kReadWriteForAll = {
      2,    0, 0, 0,                          //
      0x01, 0, 6, 0, 0xff, 0xff, 0xff, 0xff,  //
      0x04, 0, 6, 0, 0xff, 0xff, 0xff, 0xff,  //
      0x20, 0, 6, 0, 0xff, 0xff, 0xff, 0xff};
  ASSERT_THAT(dcfs::Mkdir(Mount("plain")), IsOk());
  ASSERT_THAT(dcfs::Mkdir(Mount("acl")), IsOk());
  ASSERT_THAT(syscalls::setxattr(Mount("acl"), "system.posix_acl_default",
                                 kReadWriteForAll, 0),
              IsOk());
  constexpr mode_t kUmask = 027;
  mode_t before = syscalls::umask(kUmask);
  absl::Cleanup restore = [before] { syscalls::umask(before); };
  constexpr int kNew = O_CREAT | O_EXCL | O_WRONLY;
  ASSERT_THAT(syscalls::open(Mount("plain/file"), kNew, 0666), IsOk());
  ASSERT_THAT(syscalls::open(Mount("acl/file"), kNew, 0666), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat plain, syscalls::stat(Source("plain/file")));
  EXPECT_EQ(plain.st_mode, S_IFREG | 0640);
  ASSERT_OK_AND_ASSIGN(struct stat acl, syscalls::stat(Source("acl/file")));
  EXPECT_EQ(acl.st_mode, S_IFREG | 0666);
}

}  // namespace
}  // namespace loopback
