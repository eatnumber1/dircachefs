// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/testonly/syscalls_extra.h"

#include <fcntl.h>
#include <linux/mman.h>
#include <sys/mman.h>
#include <sys/personality.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// access(2) says yes for what the process may reach and ENOENT for what is
// not there.
TEST(SyscallsExtraTest, Access) {
  EXPECT_THAT(Access("/", R_OK | X_OK), IsOk());
  EXPECT_EQ(StatusToErrno(Access("/there/is/no/such/path", F_OK)), ENOENT);
}

// personality(2) returns the persona that was in force, and kPersonalityQuery
// only reads it (Linux 6.18 kernel/exec_domain.c:SYSCALL_DEFINE1(personality)).
TEST(SyscallsExtraTest, PersonalityReadsAndSetsTheFlags) {
  ASSERT_OK_AND_ASSIGN(uint64_t before, Personality(kPersonalityQuery));
  ASSERT_OK_AND_ASSIGN(uint64_t old, Personality(before | ADDR_NO_RANDOMIZE));
  EXPECT_EQ(old, before);
  ASSERT_OK_AND_ASSIGN(uint64_t now, Personality(kPersonalityQuery));
  EXPECT_NE(now & ADDR_NO_RANDOMIZE, 0u);
  EXPECT_THAT(Personality(before), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t restored, Personality(kPersonalityQuery));
  EXPECT_EQ(restored, before);
}

// sendfile(2) reads at the offset given, writes at the output's own position,
// which moves, and says how much there was; an output opened for reading is
// EBADF.
TEST(SyscallsExtraTest, SendfileCopiesFromTheOffsetToThePosition) {
  ASSERT_OK_AND_ASSIGN(std::string directory, MakeTempDirectory("/tmp", "x"));
  std::string from = absl::StrCat(directory, "/from");
  std::string to = absl::StrCat(directory, "/to");
  constexpr mode_t kMode = 0600;
  ASSERT_OK_AND_ASSIGN(FileDescriptor made,
                       syscalls::open(from, O_WRONLY | O_CREAT, kMode));
  constexpr std::string_view kText = "abcdef";
  ASSERT_THAT(BackingPwrite(made, kText.data(), kText.size(), 0),
              ::absl_testing::IsOkAndHolds(kText.size()));
  ASSERT_OK_AND_ASSIGN(FileDescriptor in, syscalls::open(from, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(FileDescriptor out,
                       syscalls::open(to, O_WRONLY | O_CREAT, kMode));
  constexpr size_t kMoreThanThereIs = 100;
  EXPECT_THAT(Sendfile(out, in, 1, 2), ::absl_testing::IsOkAndHolds(2u));
  EXPECT_THAT(Sendfile(out, in, 4, kMoreThanThereIs),
              ::absl_testing::IsOkAndHolds(2u));
  EXPECT_THAT(ReadFileToString(to), ::absl_testing::IsOkAndHolds("bcef"));
  EXPECT_EQ(StatusToErrno(Sendfile(in, in, 0, 1).status()), EBADF);
}

// The address one past the start of a mapping, which is no page's.
void *SecondByteOf(void *mapping) {
  return &SpanOf(static_cast<std::byte *>(mapping), 2)[1];
}

// A mapping of /dev/zero is put through madvise, mprotect and mremap, and a
// shared one through remap_file_pages; an advice, a protection of an address
// that is not a page's, a new length of zero and a remap of a private mapping
// are refused with EINVAL (mm/madvise.c, mm/mprotect.c, mm/mremap.c,
// mm/mmap.c's remap_file_pages: VM_SHARED; Linux v6.12).
TEST(SyscallsExtraTest, MadviseMprotectMremapAndRemapFilePages) {
  size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  ASSERT_OK_AND_ASSIGN(FileDescriptor zero,
                       BackingOpenat(DirFd::kCwd, "/dev/zero", O_RDWR));
  ASSERT_OK_AND_ASSIGN(void *mapped,
                       syscalls::mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE,
                                      MAP_PRIVATE, zero, 0));
  EXPECT_THAT(Madvise(mapped, 2 * page, MADV_DONTNEED), IsOk());
  EXPECT_EQ(StatusToErrno(Madvise(mapped, 2 * page, -1)), EINVAL);
  EXPECT_EQ(StatusToErrno(RemapFilePages(mapped, page, 1)), EINVAL);
  EXPECT_THAT(Mprotect(mapped, 2 * page, PROT_READ), IsOk());
  EXPECT_EQ(StatusToErrno(Mprotect(SecondByteOf(mapped), page, PROT_READ)),
            EINVAL);
  EXPECT_EQ(StatusToErrno(Mremap(mapped, 2 * page, 0).status()), EINVAL);
  ASSERT_OK_AND_ASSIGN(void *moved, Mremap(mapped, 2 * page, page));
  EXPECT_THAT(syscalls::munmap(moved, page), IsOk());
  ASSERT_OK_AND_ASSIGN(void *shared,
                       syscalls::mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE,
                                      MAP_SHARED, zero, 0));
  EXPECT_THAT(RemapFilePages(shared, page, 1), IsOk());
  EXPECT_THAT(syscalls::munmap(shared, 2 * page), IsOk());
}

// io_setup(2) makes a context that io_destroy(2) takes back; zero events and
// a context the kernel never made are EINVAL (Linux 6.18 fs/aio.c).
TEST(SyscallsExtraTest, IoSetupAndDestroy) {
  ASSERT_OK_AND_ASSIGN(uint64_t context, IoSetup(1));
  EXPECT_THAT(IoDestroy(context), IsOk());
  EXPECT_EQ(StatusToErrno(IoSetup(0).status()), EINVAL);
  EXPECT_EQ(StatusToErrno(IoDestroy(0)), EINVAL);
}

// A child forked after madvise(MADV_DONTFORK) has the range unmapped, which
// mincore(2) says with ENOMEM; an address that is no page's start is EINVAL
// (mm/madvise.c, mm/mincore.c, Linux v7.3-rc7).
TEST(SyscallsExtraTest, MadviseDontForkLeavesTheRangeOutOfAChild) {
  constexpr size_t kPage = 4096;
  ASSERT_OK_AND_ASSIGN(FileDescriptor zero,
                       syscalls::open("/dev/zero", O_RDWR));
  ASSERT_OK_AND_ASSIGN(void *map,
                       syscalls::mmap(nullptr, kPage, PROT_READ | PROT_WRITE,
                                      MAP_SHARED, zero, 0));
  EXPECT_EQ(StatusToErrno(MadviseDontFork(SecondByteOf(map), 1)), EINVAL);
  ASSERT_THAT(MadviseDontFork(map, kPage), IsOk());
  // Not fork(2): the thread that ThreadSanitizer's starts in the child may map
  // memory in the hole.
  ASSERT_OK_AND_ASSIGN(pid_t pid, syscalls::clone3({}));
  if (pid == 0) {
    unsigned char resident = 0;
    syscalls::_exit(
        StatusToErrno(syscalls::mincore(map, kPage, &resident)) == ENOMEM ? 0
                                                                          : 1);
  }
  int status = 0;
  ASSERT_THAT(syscalls::waitpid(pid, &status, 0), IsOk());
  EXPECT_EQ(status, 0) << "a wait status: 0 is an exit with 0";
  EXPECT_THAT(syscalls::munmap(map, kPage), IsOk());
}

// rseq(2) unregistering an area that this thread never registered is EINVAL
// (Linux 6.18 kernel/rseq.c:SYSCALL_DEFINE4(rseq)): the call exists.
TEST(SyscallsExtraTest, RseqOfAnUnregisteredAreaIsEinval) {
  constexpr int kUnregister = 1;  // RSEQ_FLAG_UNREGISTER
  EXPECT_EQ(StatusToErrno(Rseq(nullptr, 0, kUnregister, 0)), EINVAL);
}

// bpf(2) of BPF_MAP_CREATE with an all-zero attr names no map type: EINVAL
// (EPERM where unprivileged bpf is off), where no bpf(2) is ENOSYS.
TEST(SyscallsExtraTest, BpfOfAnEmptyAttrIsRefusedButExists) {
  constexpr int kMapCreate = 0;  // BPF_MAP_CREATE
  constexpr unsigned kAttrBytes = 128;
  std::array<char, kAttrBytes> attr = {};
  EXPECT_THAT(StatusToErrno(Bpf(kMapCreate, attr.data(), kAttrBytes).status()),
              ::testing::AnyOf(EINVAL, EPERM));
}

// reboot(2) of a command the kernel does not know is EINVAL, or EPERM
// without CAP_SYS_REBOOT (Linux 6.18 kernel/reboot.c:SYSCALL_DEFINE4(reboot)):
// the call is made and the machine is not.
TEST(SyscallsExtraTest, RebootOfAnUnknownCommandIsRefused) {
  constexpr int kUnknownCommand = 0x1234;
  EXPECT_THAT(StatusToErrno(Reboot(kUnknownCommand)),
              ::testing::AnyOf(EINVAL, EPERM));
}

// cachestat(2) counts the page written through the page cache; flags other
// than 0 are EINVAL (mm/filemap.c:SYSCALL_DEFINE4(cachestat), Linux
// v7.3-rc7).
TEST(SyscallsExtraTest, Cachestat) {
  ASSERT_OK_AND_ASSIGN(std::string directory, MakeTempDirectory("/tmp", "x"));
  std::string path = absl::StrCat(directory, "/file");
  ASSERT_THAT(WriteStringToFile(path, "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, syscalls::open(path, O_RDONLY));
  struct cachestat_range range = {.off = 0, .len = 0};  // the whole file
  struct cachestat cstat = {};
  EXPECT_THAT(Cachestat(file, range, cstat, 0), IsOk());
  EXPECT_EQ(cstat.nr_cache, 1u);
  EXPECT_EQ(StatusToErrno(Cachestat(file, range, cstat, 1)), EINVAL);
}

// io_submit(2) of two reads and io_getevents(2) return each read's tag and
// byte count (fs/aio.c: the event's data is the iocb's aio_data, res the
// result of the read).
TEST(SyscallsExtraTest, IoSubmitReadAndGeteventsReturnTheTagsAndSizes) {
  ASSERT_OK_AND_ASSIGN(std::string directory, MakeTempDirectory("/tmp", "x"));
  std::string path = absl::StrCat(directory, "/file");
  constexpr std::string_view kContents = "abcdef";
  constexpr unsigned kRequests = 2;
  constexpr uint64_t kFirstTag = 11;
  constexpr uint64_t kSecondTag = 22;
  constexpr size_t kChunk = 4;
  ASSERT_THAT(WriteStringToFile(path, kContents), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, syscalls::open(path, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(uint64_t context, IoSetup(kRequests));
  std::array<std::byte, kChunk> first = {};
  std::array<std::byte, kChunk> second = {};
  ASSERT_THAT(IoSubmitRead(context, file, first, 0, kFirstTag), IsOk());
  ASSERT_THAT(IoSubmitRead(context, file, second, kChunk, kSecondTag), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<IoEvent> events,
                       IoGetevents(context, kRequests, kRequests));
  ASSERT_EQ(events.size(), kRequests);
  // A buffered read finishes in the submit's own call, so in submit order.
  EXPECT_EQ(events[0].tag, kFirstTag);
  EXPECT_EQ(events[0].result, kChunk);
  EXPECT_EQ(events[1].tag, kSecondTag);
  EXPECT_EQ(events[1].result, kContents.size() - kChunk);
  EXPECT_EQ(
      std::string_view(reinterpret_cast<const char *>(first.data()), kChunk),
      "abcd");
  EXPECT_EQ(std::string_view(reinterpret_cast<const char *>(second.data()),
                             kContents.size() - kChunk),
            "ef");
  EXPECT_THAT(IoDestroy(context), IsOk());
}

// io_submit(2) of a write puts the bytes in the file and reports their count.
TEST(SyscallsExtraTest, IoSubmitWriteWritesTheBytes) {
  ASSERT_OK_AND_ASSIGN(std::string directory, MakeTempDirectory("/tmp", "x"));
  std::string path = absl::StrCat(directory, "/file");
  constexpr std::string_view kData = "wxyz";
  constexpr uint64_t kTag = 7;
  ASSERT_THAT(WriteStringToFile(path, "abcdefgh"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, syscalls::open(path, O_RDWR));
  ASSERT_OK_AND_ASSIGN(uint64_t context, IoSetup(1));
  ASSERT_THAT(
      IoSubmitWrite(context, file,
                    std::as_bytes(std::span(kData.data(), kData.size())), 2,
                    kTag),
      IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<IoEvent> events, IoGetevents(context, 1, 1));
  ASSERT_EQ(events.size(), 1u);
  EXPECT_EQ(events[0].tag, kTag);
  EXPECT_EQ(events[0].result, kData.size());
  EXPECT_THAT(ReadFileToString(path), ::absl_testing::IsOkAndHolds("abwxyzgh"));
  EXPECT_THAT(IoDestroy(context), IsOk());
}

TEST(SyscallsExtraTest, IoSubmitWriteOnAnUnknownContextIsEinval) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       syscalls::open("/dev/null", O_WRONLY));
  std::array<std::byte, 1> data = {};
  EXPECT_EQ(StatusToErrno(IoSubmitWrite(0, file, data, 0, 0)), EINVAL);
}

// A context the kernel never made is EINVAL for each (fs/aio.c: lookup_ioctx
// fails in io_submit and io_getevents).
TEST(SyscallsExtraTest, IoSubmitReadOnAnUnknownContextIsEinval) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       syscalls::open("/dev/null", O_RDONLY));
  std::array<std::byte, 1> buffer = {};
  EXPECT_EQ(StatusToErrno(IoSubmitRead(0, file, buffer, 0, 0)), EINVAL);
}

TEST(SyscallsExtraTest, IoGeteventsOnAnUnknownContextIsEinval) {
  EXPECT_EQ(StatusToErrno(IoGetevents(0, 1, 1).status()), EINVAL);
}

// An epoll instance takes a socket, and refuses itself (epoll_ctl(2):
// EINVAL when the file is the instance).
TEST(SyscallsExtraTest, EpollCtlAddForInputTakesASocketAndRefusesItself) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor epoll, EpollCreate1());
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  EXPECT_THAT(EpollCtlAddForInput(epoll, pair.first), IsOk());
  EXPECT_EQ(StatusToErrno(EpollCtlAddForInput(epoll, epoll)), EINVAL);
}

// No descriptor number is free under a limit of 0, so epoll_create1(2)
// fails with EMFILE; the limit is put back whatever the test does.
TEST(SyscallsExtraTest, EpollCreate1FailsWithEmfileWhenNoDescriptorIsFree) {
  ASSERT_OK_AND_ASSIGN(struct rlimit saved, syscalls::getrlimit(RLIMIT_NOFILE));
  absl::Cleanup restore = [&] {
    syscalls::setrlimit(RLIMIT_NOFILE, saved).IgnoreError();
  };
  ASSERT_THAT(syscalls::setrlimit(RLIMIT_NOFILE,
                                  {.rlim_cur = 0, .rlim_max = saved.rlim_max}),
              IsOk());
  EXPECT_EQ(StatusToErrno(EpollCreate1().status()), EMFILE);
}

// A memfd sent over a socket with sendmsg(2) arrives as a new descriptor of
// the same file, and its number is the one DescriptorNumbers reports.
TEST(SyscallsExtraTest, SendmsgPassesAMemfdToRecvmsg) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor memfd, MemfdCreate("test", 0));
  constexpr std::string_view kContents = "from the memfd";
  ASSERT_OK_AND_ASSIGN(size_t written, BackingPwrite(memfd, kContents.data(),
                                                     kContents.size(), 0));
  ASSERT_EQ(written, kContents.size());
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  std::array<std::byte, 2> data = {std::byte{1}, std::byte{2}};
  std::array<const FileDescriptor *, 1> fds = {&memfd};
  ASSERT_OK_AND_ASSIGN(size_t sent, syscalls::sendmsg(pair.first, data, fds));
  EXPECT_EQ(sent, data.size());

  std::array<std::byte, 2> buffer = {};
  ASSERT_OK_AND_ASSIGN(syscalls::ReceivedMessage received,
                       syscalls::recvmsg(pair.second, buffer, 2));
  EXPECT_EQ(received.size, data.size());
  ASSERT_EQ(received.fds.size(), 1u);
  std::string read_back(kContents.size(), '\0');
  ASSERT_OK_AND_ASSIGN(
      size_t count,
      BackingPread(received.fds[0], read_back.data(), read_back.size(), 0));
  EXPECT_EQ(count, kContents.size());
  EXPECT_EQ(read_back, kContents);
  EXPECT_THAT(DescriptorNumbers(received.fds), ::testing::SizeIs(1));
}

// shutdown(2) ends the stream for the peer even while a duplicate of the
// shut-down descriptor is open, which closing the original would not.
TEST(SyscallsExtraTest, ShutdownEndsThePeersStreamThoughADuplicateIsOpen) {
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_OK_AND_ASSIGN(FileDescriptor duplicate, syscalls::dup(pair.first));
  ASSERT_THAT(Shutdown(pair.first, SHUT_RDWR), IsOk());
  std::array<std::byte, 1> buffer = {};
  ASSERT_OK_AND_ASSIGN(syscalls::ReceivedMessage received,
                       syscalls::recvmsg(pair.second, buffer, 0));
  EXPECT_EQ(received.size, 0u);  // the end of the stream
  // A descriptor that is not a connected socket is refused.
  ASSERT_OK_AND_ASSIGN(FileDescriptor memfd, MemfdCreate("m", 0));
  EXPECT_EQ(StatusToErrno(Shutdown(memfd, SHUT_RDWR)), ENOTSOCK);
}

// Descriptors beyond max_fds are DataLoss: the kernel closes the surplus.
TEST(SyscallsExtraTest, RecvmsgRefusesMoreDescriptorsThanItWasGiven) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor first, MemfdCreate("a", 0));
  ASSERT_OK_AND_ASSIGN(FileDescriptor second, MemfdCreate("b", 0));
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  std::array<std::byte, 1> data = {std::byte{1}};
  std::array<const FileDescriptor *, 2> fds = {&first, &second};
  ASSERT_THAT(syscalls::sendmsg(pair.first, data, fds), IsOk());
  std::array<std::byte, 1> buffer = {};
  EXPECT_EQ(syscalls::recvmsg(pair.second, buffer, 1).status().code(),
            absl::StatusCode::kDataLoss);
}

// Three descriptors sent to a buffer that holds two: the kernel installs two,
// drops the third and sets MSG_CTRUNC (man 7 unix). The two it installed are
// closed again, so the refusal leaks nothing.
TEST(SyscallsExtraTest, RecvmsgRefusesATruncatedControlMessage) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor first, MemfdCreate("a", 0));
  ASSERT_OK_AND_ASSIGN(FileDescriptor second, MemfdCreate("b", 0));
  ASSERT_OK_AND_ASSIGN(FileDescriptor third, MemfdCreate("c", 0));
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  std::array<std::byte, 1> data = {std::byte{1}};
  constexpr size_t kSent = 3;
  std::array<const FileDescriptor *, kSent> fds = {&first, &second, &third};
  ASSERT_THAT(syscalls::sendmsg(pair.first, data, fds), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before,
                       ListDirectory("/proc/self/fd"));
  std::array<std::byte, 1> buffer = {};
  EXPECT_EQ(syscalls::recvmsg(pair.second, buffer, 2).status().code(),
            absl::StatusCode::kDataLoss);
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> after,
                       ListDirectory("/proc/self/fd"));
  EXPECT_EQ(after.size(), before.size());
}

// A listening socket takes a connection made before accept4(2) is called (it
// waits in the backlog, unix(7)), and both ends then carry bytes: the order
// in which a peer connects and the host accepts is the caller's.
TEST(SyscallsExtraTest, ListenUnixTakesAConnectionBeforeItIsAccepted) {
  ASSERT_OK_AND_ASSIGN(std::string directory, MakeTempDirectory("/tmp", "x"));
  std::string path = absl::StrCat(directory, "/sock");
  ASSERT_OK_AND_ASSIGN(FileDescriptor listener, ListenUnix(path, 1));
  ASSERT_OK_AND_ASSIGN(FileDescriptor client, ConnectUnix(path));
  ASSERT_OK_AND_ASSIGN(FileDescriptor accepted, Accept4(listener, 0));
  std::array<std::byte, 1> sent = {std::byte{'x'}};
  ASSERT_THAT(syscalls::sendmsg(client, sent, {}), IsOk());
  std::array<std::byte, 1> received = {};
  ASSERT_OK_AND_ASSIGN(syscalls::ReceivedMessage message,
                       syscalls::recvmsg(accepted, received, 0));
  EXPECT_EQ(message.size, 1u);
  EXPECT_EQ(received, sent);
}

// A datagram sent to the bound path arrives whole.
TEST(SyscallsExtraTest, ConnectUnixDatagramReachesTheBoundPath) {
  ASSERT_OK_AND_ASSIGN(std::string directory, MakeTempDirectory("/tmp", "x"));
  std::string path = absl::StrCat(directory, "/dgram");
  ASSERT_OK_AND_ASSIGN(FileDescriptor server, BindUnixDatagram(path));
  ASSERT_OK_AND_ASSIGN(FileDescriptor client, ConnectUnixDatagram(path));
  constexpr std::string_view kText = "abc";
  ASSERT_THAT(syscalls::send(client, kText.data(), kText.size(), 0), IsOk());
  std::array<std::byte, kText.size() + 1> received = {};
  ASSERT_OK_AND_ASSIGN(syscalls::ReceivedMessage message,
                       syscalls::recvmsg(server, received, 0));
  EXPECT_EQ(message.size, kText.size());
  EXPECT_EQ(static_cast<char>(received[1]), 'b');
}

// The datagram twins refuse a path that does not fit, and a path with no
// socket (ENOENT), as the stream ones do.
TEST(SyscallsExtraTest, DatagramSocketsReportTheirErrors) {
  constexpr size_t kSunPathBytes = 108;
  std::string too_long(kSunPathBytes, 'a');
  EXPECT_EQ(StatusToErrno(BindUnixDatagram(too_long).status()), EINVAL);
  EXPECT_EQ(StatusToErrno(ConnectUnixDatagram(too_long).status()), EINVAL);
  ASSERT_OK_AND_ASSIGN(std::string directory, MakeTempDirectory("/tmp", "x"));
  std::string path = absl::StrCat(directory, "/dgram");
  ASSERT_OK_AND_ASSIGN(FileDescriptor server, BindUnixDatagram(path));
  EXPECT_EQ(StatusToErrno(BindUnixDatagram(path).status()), EADDRINUSE);
  EXPECT_EQ(
      StatusToErrno(ConnectUnixDatagram(absl::StrCat(path, "x")).status()),
      ENOENT);
}

// A descriptor left at a number by dup2(2), as a parent leaves one for its
// child, is adopted and works; a number that is not open is EBADF.
TEST(SyscallsExtraTest, AdoptInheritedDescriptorTakesAnOpenNumber) {
  constexpr int kInheritedNumber = 900;
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSERT_THAT(syscalls::dup2(pair.first, kInheritedNumber), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor adopted,
                       AdoptInheritedDescriptor(kInheritedNumber));
  std::array<std::byte, 1> sent = {std::byte{'y'}};
  ASSERT_THAT(syscalls::sendmsg(adopted, sent, {}), IsOk());
  std::array<std::byte, 1> received = {};
  ASSERT_OK_AND_ASSIGN(syscalls::ReceivedMessage message,
                       syscalls::recvmsg(pair.second, received, 0));
  EXPECT_EQ(message.size, 1u);
  EXPECT_EQ(
      StatusToErrno(AdoptInheritedDescriptor(kInheritedNumber + 1).status()),
      EBADF);
}

// A path that does not fit sockaddr_un's sun_path (108 bytes with the
// terminator, unix(7)) is refused before any socket is made; a path that is
// bound already is EADDRINUSE; a path with no socket is ENOENT; a socket that
// is not listening cannot accept (EINVAL).
TEST(SyscallsExtraTest, ListenUnixAndConnectUnixReportTheirErrors) {
  constexpr size_t kSunPathBytes = 108;
  std::string too_long(kSunPathBytes, 'a');
  // One byte less fits, with its terminator: a relative path, as the time-
  // travel host's, in a directory of its own.
  ASSERT_OK_AND_ASSIGN(std::string home, syscalls::getcwd());
  ASSERT_OK_AND_ASSIGN(std::string where, MakeTempDirectory("/tmp", "x"));
  ASSERT_THAT(syscalls::chdir(where), IsOk());
  absl::StatusOr<FileDescriptor> longest =
      ListenUnix(std::string(kSunPathBytes - 1, 'a'), 1);
  ASSERT_THAT(syscalls::chdir(home), IsOk());
  EXPECT_THAT(longest, IsOk());
  EXPECT_EQ(StatusToErrno(ListenUnix(too_long, 1).status()), EINVAL);
  EXPECT_EQ(StatusToErrno(ConnectUnix(too_long).status()), EINVAL);
  ASSERT_OK_AND_ASSIGN(std::string directory, MakeTempDirectory("/tmp", "x"));
  std::string path = absl::StrCat(directory, "/sock");
  ASSERT_OK_AND_ASSIGN(FileDescriptor listener, ListenUnix(path, 1));
  EXPECT_EQ(StatusToErrno(ListenUnix(path, 1).status()), EADDRINUSE);
  EXPECT_EQ(StatusToErrno(ConnectUnix(absl::StrCat(path, "x")).status()),
            ENOENT);
  ASSERT_OK_AND_ASSIGN(auto pair,
                       syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  EXPECT_EQ(StatusToErrno(Accept4(pair.first, 0).status()), EINVAL);
}

}  // namespace
}  // namespace dcfs
