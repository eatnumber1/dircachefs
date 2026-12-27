// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/daemon_calls.h"

#include <string>
#include <string_view>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::Key;
using ::testing::Not;
using ::testing::Pair;
using ::testing::UnorderedElementsAre;

// A call of every kind.
constexpr std::string_view kRaw =
    "520   read(8</dev/fuse>, \"/\\0\\0\\0\\1\\0\\0\\0X\\0\\0\"...,"
    " 1052672) = 44\n"
    "520   poll([{fd=8</dev/fuse>, events=POLLIN}], 1, 0) = 0 (Time"
    "out)\n"
    "520   openat(3</src/t>, \"new\", O_WRONLY|O_CREAT|O_TRUNC|O_CL"
    "OEXEC, 0100666) = 10</src/t/new>\n"
    "520   statx(10</src/t/new>, \"\", AT_EMPTY_PATH, STATX_ALL, {s"
    "tx_mask=STATX_ALL, ...}) = 0\n"
    "520   open_by_handle_at(3</src/t>, {handle_bytes=8, handle_typ"
    "e=1, f_handle=\"\\x11\"}, O_RDONLY|O_PATH) = 9</>\n"
    "520   ioctl(9</>, FS_IOC_GETVERSION, 0x7ffd) = 0\n"
    "520   openat(AT_FDCWD</>, \"/proc/self/fd/9\", O_RDONLY|O_CLOE"
    "XEC) = 11</>\n"
    "520   openat(AT_FDCWD</>, \"/proc/1118/task/1118/status\", O_R"
    "DONLY) = 9</proc/1118/task/1118/status>\n"
    "520   read(9</proc/1118/task/1118/status>, \"Name:\\tchmod\\n"
    "\"..., 1024) = 1024\n"
    "520   fcntl(5</cache/dcfs.db>, F_SETLK, {l_type=F_RDLCK}) = 0"
    "\n"
    "520   pwrite64(5</cache/dcfs.db-wal>, \"\\0\\0\", 8, 0) = 8\n"
    "520   pwritev2(10</src/t/new>, [{iov_base=\"x\", iov_len=1}], 1, "
    "0, RWF_NOAPPEND) = 1\n"
    "520   getxattr(\"/proc/self/fd/9\", \"security.capability\", N"
    "ULL, 0) = -1 ENODATA (No data available)\n"
    "520   openat(AT_FDCWD</>, \"/etc/passwd\", O_RDONLY) = 12</etc"
    "/passwd>\n"
    "520   statx(AT_FDCWD</>, \"relative\", 0, STATX_ALL, 0x7ffd) ="
    " -1 ENOENT (No such file or directory)\n"
    "520   unlinkat(AT_FDCWD</>, \"/src/t/victim\", 0) = 0\n"
    "520   write(8</dev/fuse>, \"/x\", 2) = 2\n"
    "520   write(2</tmp/dcfs-2.log>, \"I1007 sqlite3_step: BEGIN\","
    " 25) = 25\n"
    "520   fsync(5</cache/dcfs.db-wal>) = 0\n"
    "520   syncfs(3</src/t>)             = 0\n"
    "520   mmap(NULL, 4096, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_A"
    "NONYMOUS, -1, 0) = 0x7f00\n";

// UBSan's probe, between two calls of the daemon's own.
constexpr std::string_view kProbe =
    "520   read(8</dev/fuse>, \"/\\0\\0\\0\\1\\0\\0\\0X\\0\\0\"...,"
    " 1052672) = 44\n"
    "520   pipe2([11<pipe:[1358]>, 12<pipe:[1358]>], 0) = 0\n"
    "520   fcntl(12<pipe:[1358]>, F_GETFL)   = 0x1 (flags O_WRONLY)"
    "\n"
    "520   fcntl(12<pipe:[1358]>, F_SETFL, O_WRONLY|O_NONBLOCK) = 0"
    "\n"
    "520   write(12<pipe:[1358]>, \"\\0\\0\\0\\0\\0\\0\\0\\0 xq\\32"
    "3\\263U\\0\\0\", 16) = 16\n"
    "520   close(11<pipe:[1358]>)            = 0\n"
    "520   close(12<pipe:[1358]>)            = 0\n"
    "520   openat(3</src/t>, \"new\", O_RDONLY) = 10</src/t/new>\n";

// Other uses of a pipe: a daemon's own, a write of another size, and one that
// is left open.
constexpr std::string_view kMine =
    "520   pipe2([11<pipe:[7]>, 12<pipe:[7]>], O_CLOEXEC) = 0\n"
    "520   write(12<pipe:[7]>, \"abcdefgh\", 8) = 8\n"
    "520   write(12<pipe:[7]>, \"\\0\\0\\0\\0\\0\\0\\0\\0 xq\\323\\"
    "263U\\0\\0\", 16) = 16\n"
    "520   read(11<pipe:[7]>, \"abcdefgh\", 4096) = 8\n"
    "520   fcntl(12<pipe:[7]>, F_SETFD, FD_CLOEXEC) = 0\n"
    "520   close(11<pipe:[7]>)               = 0\n";

std::vector<DaemonCall> Calls(std::string_view log, bool ubsan = false) {
  return DaemonCallsIn(log, {.source = "/src/t", .cache = "/cache"}, ubsan);
}

std::vector<std::string> Lines(std::string_view log, bool ubsan = false) {
  std::vector<std::string> lines;
  for (const DaemonCall &call : Calls(log, ubsan)) {
    lines.push_back(call.Line());
  }
  return lines;
}

TEST(DaemonCallsTest, EveryCallHasItsKind) {
  EXPECT_THAT(Lines(kRaw),
              ElementsAre("read(fuse)", "poll(fuse)", "openat(backing)",
                          "statx(backing)", "open_by_handle_at(backing)",
                          "ioctl(backing)", "openat(procfd)", "openat(proc)",
                          "read(proc)", "fcntl(cache)", "pwrite64(cache)",
                          "pwritev2(backing)", "getxattr(procfd) !ENODATA",
                          "openat(other)", "statx(other) !ENOENT",
                          "unlinkat(backing)", "write(fuse)", "write(log)",
                          "fsync(cache)", "syncfs(backing)"));
}

// The I/O counters of a disk are no backing file; any other call on one, or a
// read of another file below /sys, still counts as one.
TEST(DaemonCallsTest, ADisksCountersAreAKindOfTheirOwn) {
  constexpr std::string_view kStat =
      "520   pread64(9</sys/devices/pci0000:00/virtio2/block/vdc/stat>, "
      "\"  5\"..., 512, 0) = 153\n"
      "520   close(9</sys/devices/pci0000:00/virtio2/block/vdc/stat>) = 0\n"
      "520   pread64(9</sys/devices/pci0000:00/virtio2/block/vdc/dev>, "
      "\"254:32\\n\", 512, 0) = 7\n"
      "520   pread64(9</d1/stat>, \"x\", 512, 0) = 1\n";
  EXPECT_THAT(Lines(kStat),
              ElementsAre("pread64(diskstat)", "close(backing)",
                          "pread64(backing)", "pread64(backing)"));
  std::vector<DaemonCall> calls = Calls(kStat);
  EXPECT_THAT(
      GoldenLines(calls),
      ElementsAre("close(backing)", "pread64(backing)", "pread64(backing)"));
  EXPECT_THAT(CountCalls(calls), Not(Contains(Key("diskstat"))));
}

TEST(DaemonCallsTest, ADescriptorOfTheCloneIsBacking) {
  constexpr std::string_view kClone =
      "520   getdents64(13</d1>, 0x5500, 32768) = 0\n"
      "[pid   521] fstatfs(14</>, {f_type=EXT2_SUPER_MAGIC}) = 0\n"
      "520   fstat(15</cache/dcfs.db>, {st_mode=S_IFREG}) = 0\n"
      "520   close(16</dev/null>) = 0\n"
      "520   close(17<pipe:[7]>) = 0\n";
  EXPECT_THAT(Lines(kClone),
              ElementsAre("getdents64(backing)", "fstatfs(backing)",
                          "fstat(cache)", "close(other)", "close(other)"));
}

TEST(DaemonCallsTest, AGoldenHasTheCallsOnTheBackingAndThoseNobodyExpects) {
  EXPECT_THAT(GoldenLines(Calls(kRaw)),
              ElementsAre("openat(backing)", "statx(backing)",
                          "open_by_handle_at(backing)", "ioctl(backing)",
                          "openat(procfd)", "pwritev2(backing)",
                          "getxattr(procfd) !ENODATA", "openat(other)",
                          "statx(other) !ENOENT", "unlinkat(backing)",
                          "syncfs(backing)"));
}

TEST(DaemonCallsTest, EachKindIsCounted) {
  EXPECT_THAT(CountCalls(Calls(kRaw)),
              UnorderedElementsAre(
                  Pair("backing", 7), Pair("procfd", 2), Pair("other", 2),
                  Pair("cache", 3), Pair("proc", 2), Pair("fuse", 3),
                  Pair("log", 1), Pair("sanitizer", 0), Pair("sync", 2)));
}

TEST(DaemonCallsTest, UbsansProbeIsNotTheDaemons) {
  EXPECT_THAT(Lines(kProbe),
              ElementsAre("read(fuse)", "pipe2(other)", "fcntl(other)",
                          "fcntl(other)", "write(other)", "close(other)",
                          "close(other)", "openat(backing)"));
  EXPECT_THAT(
      Lines(kProbe, /*ubsan=*/true),
      ElementsAre("read(fuse)", "pipe2(sanitizer)", "fcntl(sanitizer)",
                  "fcntl(sanitizer)", "write(sanitizer)", "close(sanitizer)",
                  "close(sanitizer)", "openat(backing)"));
  EXPECT_THAT(GoldenLines(Calls(kProbe, /*ubsan=*/true)),
              ElementsAre("openat(backing)"));
}

TEST(DaemonCallsTest, OnlyTheProbesExactCallsAreUbsans) {
  EXPECT_THAT(Lines(kMine, /*ubsan=*/true),
              ElementsAre("pipe2(other)", "write(other)", "write(other)",
                          "read(other)", "fcntl(other)", "close(other)"));
}

TEST(DaemonCallsTest, ACountAboveItsBudgetIsAProblem) {
  constexpr std::string_view kBudgets =
      "# comment\nop backing 6\nop sync 2   # seen 1..2\nother backing 0\n";
  EXPECT_THAT(BudgetProblems(kBudgets, "op",
                             {{"backing", 6}, {"sync", 1}, {"procfd", 9}}),
              IsEmpty());
  EXPECT_THAT(
      BudgetProblems(kBudgets, "op", {{"backing", 7}, {"sync", 2}}),
      ElementsAre("op backing: count rose from 6 to 7; raising a budget is a "
                  "deliberate edit of syscall_budgets.txt whose commit says "
                  "why"));
}

TEST(DaemonCallsTest, WhatIsNotHeldIsAProblem) {
  EXPECT_THAT(BudgetProblems("op backing 6\n", "op", {{"sync", 2}}),
              ElementsAre("op backing: it was not counted"));
  EXPECT_THAT(BudgetProblems("op backing 6\n", "new", {{"backing", 1}}),
              ElementsAre("new: it has no budget"));
  EXPECT_THAT(BudgetProblems("op backing x\n", "op", {{"backing", 1}}),
              ElementsAre("no budget: op backing x"));
}

}  // namespace
}  // namespace dcfs
