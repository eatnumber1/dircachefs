// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/syscalls_extra.h"

#include <fcntl.h>
#include <linux/mman.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <string>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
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

// io_setup(2) makes a context that io_destroy(2) takes back; zero events and
// a context the kernel never made are EINVAL (Linux 6.18 fs/aio.c).
TEST(SyscallsExtraTest, IoSetupAndDestroy) {
  ASSERT_OK_AND_ASSIGN(uint64_t context, IoSetup(1));
  EXPECT_THAT(IoDestroy(context), IsOk());
  EXPECT_EQ(StatusToErrno(IoSetup(0).status()), EINVAL);
  EXPECT_EQ(StatusToErrno(IoDestroy(0)), EINVAL);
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
  ASSERT_OK_AND_ASSIGN(std::string directory,
                       testonly::MakeTempDirectory("/tmp", "x"));
  std::string path = absl::StrCat(directory, "/file");
  ASSERT_THAT(testonly::WriteStringToFile(path, "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor file, syscalls::open(path, O_RDONLY));
  struct cachestat_range range = {.off = 0, .len = 0};  // the whole file
  struct cachestat cstat = {};
  EXPECT_THAT(Cachestat(file, range, cstat, 0), IsOk());
  EXPECT_EQ(cstat.nr_cache, 1u);
  EXPECT_EQ(StatusToErrno(Cachestat(file, range, cstat, 1)), EINVAL);
}

}  // namespace
}  // namespace dcfs
