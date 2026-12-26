// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The first process of the QEMU boot test's guest (qemu_boot_test.cc): it
// opens the console, prints the kernel's release as uname(2) reports it and
// whether the kernel's BTF (/sys/kernel/btf/vmlinux, what the need kprobes
// reads) is there, runs the runtime check of each need the kernels provide
// (kNeedChecks), and reboots, which `reboot=t` and QEMU's -no-reboot turn
// into QEMU's exit. Linked statically: the guest's initramfs holds this one
// file.
#include <fcntl.h>
#include <linux/dm-ioctl.h>
#include <linux/fuse.h>
#include <linux/loop.h>
#include <linux/mman.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/ioctl_named_requests.h"  // IWYU pragma: keep
#include "bedrock/testonly/syscalls_extra.h"

namespace {

// The modes of /dev and of the console's device file.
constexpr mode_t kDirectoryMode = 0755;
constexpr mode_t kConsoleMode = 0600;

// The console's device number: the kernel's tty driver, minor 1.
constexpr unsigned kConsoleMajor = 5;
constexpr unsigned kConsoleMinor = 1;

// Whether `status` is the errno `error`: the one the init accepts (a
// directory that is there, a mount that is made).
bool IsErrno(const absl::Status &status, int error) {
  return dcfs::StatusToErrno(status) == error;
}

// Makes the directory `path` unless it is there.
absl::Status MakeDirectory(std::string_view path) {
  absl::Status made = dcfs::syscalls::mkdir(path, kDirectoryMode);
  return IsErrno(made, EEXIST) ? absl::OkStatus() : made;
}

// Makes /dev/console (the kernel's devtmpfs may have made it already) and
// makes it standard input, output and error, so that what this process prints
// goes to the serial port the kernel's console is. The descriptor it returns
// may be one of the three (the init starts with none open): the caller keeps
// it open.
absl::StatusOr<dcfs::FileDescriptor> OpenConsole() {
  RETURN_IF_ERROR(MakeDirectory("/dev"));
  absl::Status made = dcfs::syscalls::mknodat(
      dcfs::DirFd::kCwd, "/dev/console", S_IFCHR | kConsoleMode,
      makedev(kConsoleMajor, kConsoleMinor));
  if (!IsErrno(made, EEXIST)) RETURN_IF_ERROR(made);
  ASSIGN_OR_RETURN(dcfs::FileDescriptor console,
                   dcfs::syscalls::open("/dev/console", O_RDWR));
  for (int standard : {0, 1, 2}) {
    RETURN_IF_ERROR(dcfs::syscalls::dup2(console, standard));
  }
  return console;
}

// Mounts the pseudo file system `type` on `target`, making the directory if
// the kernel has not; an already mounted one is fine.
absl::Status MountPseudo(std::string_view type, std::string_view target) {
  RETURN_IF_ERROR(MakeDirectory(target));
  std::string type_name(type);
  absl::Status mounted = dcfs::syscalls::mount(type_name.c_str(), target,
                                               type_name.c_str(), 0, nullptr);
  return IsErrno(mounted, EBUSY) ? absl::OkStatus() : mounted;
}

// Whether the kernel's BTF is readable: sysfs shows it only for a kernel built
// with DEBUG_INFO_BTF.
bool HasBtf() {
  return MountPseudo("sysfs", "/sys").ok() &&
         dcfs::Access("/sys/kernel/btf/vmlinux", R_OK).ok();
}

// Writes `text` to the file `path`, which the kernel takes as one command.
absl::Status WriteCommand(std::string_view path, std::string_view text) {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor file,
                   dcfs::syscalls::open(path, O_WRONLY | O_APPEND));
  return dcfs::syscalls::write(file, text.data(), text.size()).status();
}

// The check of one need: ok when the need works in this guest, else why not.
using Check = absl::Status (*)();

// kprobes: what the row of the need promises and the cost attribution and
// the flight probe use. tracefs mounts and takes a kprobe event (TRACING and
// KPROBE_EVENTS); the perf event source "kprobe" is registered (PERF_EVENTS,
// which BPF's kprobe programs attach through); and bpf(2) exists
// (BPF_SYSCALL: an empty attribute is refused, but not as ENOSYS).
absl::Status CheckKprobes() {
  RETURN_IF_ERROR(MountPseudo("sysfs", "/sys"));
  RETURN_IF_ERROR(MountPseudo("tracefs", "/sys/kernel/tracing"));
  constexpr std::string_view kEvents = "/sys/kernel/tracing/kprobe_events";
  RETURN_IF_ERROR(WriteCommand(kEvents, "p:qemu_boot_probe vfs_read\n"));
  RETURN_IF_ERROR(WriteCommand(kEvents, "-:qemu_boot_probe\n"));
  RETURN_IF_ERROR(
      dcfs::Access("/sys/bus/event_source/devices/kprobe/type", R_OK));
  constexpr int kMapCreate = 0;  // BPF_MAP_CREATE, <linux/bpf.h>
  constexpr unsigned kAttrBytes = 128;
  std::array<char, kAttrBytes> attr = {};
  absl::Status bpf = dcfs::Bpf(kMapCreate, attr.data(), kAttrBytes).status();
  if (absl::IsUnimplemented(bpf)) return bpf;
  return absl::OkStatus();
}

// fail_alloc: failslab's controls are in debugfs
// (lib/Kconfig.debug:FAILSLAB, FAULT_INJECTION_DEBUG_FS), and the one that
// takes the failure rate can be read.
absl::Status CheckFailAlloc() {
  RETURN_IF_ERROR(MountPseudo("sysfs", "/sys"));
  RETURN_IF_ERROR(MountPseudo("debugfs", "/sys/kernel/debug"));
  return dcfs::Access("/sys/kernel/debug/failslab/probability", R_OK);
}

// shrinker_debug: the shrinkers' files are in debugfs (mm/Kconfig:
// SHRINKER_DEBUG).
absl::Status CheckShrinkerDebug() {
  RETURN_IF_ERROR(MountPseudo("sysfs", "/sys"));
  RETURN_IF_ERROR(MountPseudo("debugfs", "/sys/kernel/debug"));
  return dcfs::Access("/sys/kernel/debug/shrinker", R_OK);
}

// aio: io_setup(2) exists and makes a context.
absl::Status CheckAio() {
  ASSIGN_OR_RETURN(uint64_t context, dcfs::IoSetup(1));
  return dcfs::IoDestroy(context);
}

// cachestat: cachestat(2) exists (init/Kconfig:CACHESTAT_SYSCALL) and answers
// for a file of the guest's root.
absl::Status CheckCachestat() {
  ASSIGN_OR_RETURN(dcfs::FileDescriptor file,
                   dcfs::syscalls::open("/init", O_RDONLY));
  struct cachestat_range range = {.off = 0, .len = 0};  // the whole file
  struct cachestat cstat = {};
  return dcfs::Cachestat(file, range, cstat, 0);
}

// cross_memory_attach: process_vm_readv(2) exists
// (init/Kconfig:CROSS_MEMORY_ATTACH; a kernel without it answers ENOSYS) and
// reads this process's own memory: the bytes come back.
absl::Status CheckCrossMemoryAttach() {
  constexpr std::string_view kBytes = "cross_memory_attach";
  std::string read(kBytes.size(), '\0');
  ASSIGN_OR_RETURN(size_t n,
                   dcfs::syscalls::process_vm_readv(
                       dcfs::syscalls::getpid(), std::span<char>(read),
                       reinterpret_cast<uint64_t>(kBytes.data())));
  if (n != kBytes.size() || read != kBytes) {
    return dcfs::InternalErrorBuilder()
           << "process_vm_readv of this process read " << n << " bytes, \""
           << read.substr(0, n) << "\"";
  }
  return absl::OkStatus();
}

#ifdef __x86_64__
// getpid(2) made as an i386 program makes it: `int $0x80`, with the number of
// arch/x86/entry/syscalls/syscall_32.tbl in eax. The gate exists only with
// CONFIG_IA32_EMULATION; without it the instruction is a SIGSEGV.
int GetpidByInt80() {
  constexpr int kI386Getpid = 20;  // 64-bit programs' 20 is writev(2)
  int result = kI386Getpid;
  // The kernel's entry may change r8 to r11, which an i386 program lacks.
  asm volatile("int $0x80"
               : "+a"(result)
               :
               : "r8", "r9", "r10", "r11", "cc", "memory");
  return result;
}

// ia32_emulation: a system call of the i386 table works from a 64-bit program
// (arch/x86/Kconfig:IA32_EMULATION). A child makes it, since the kernel
// without the option kills whoever does, and the init's death is a panic.
absl::Status CheckIa32Emulation() {
  ASSIGN_OR_RETURN(pid_t child, dcfs::syscalls::fork());
  if (child == 0) {
    dcfs::syscalls::_exit(GetpidByInt80() == dcfs::syscalls::getpid() ? 0 : 1);
  }
  ASSIGN_OR_RETURN(dcfs::syscalls::WaitIdResult ended,
                   dcfs::syscalls::waitid(child, WEXITED));
  if (ended.code != CLD_EXITED) {
    return dcfs::InternalErrorBuilder()
           << "int $0x80 ended its process with signal " << ended.status;
  }
  if (ended.status != 0) {
    return dcfs::InternalErrorBuilder()
           << "the i386 getpid is not the process's pid";
  }
  return absl::OkStatus();
}
#endif  // __x86_64__

// proc_children: /proc/PID/task/TID/children is there
// (fs/proc/Kconfig:PROC_CHILDREN); the process's first thread's TID is its
// PID.
absl::Status CheckProcChildren() {
  RETURN_IF_ERROR(MountPseudo("proc", "/proc"));
  return dcfs::Access(
      absl::StrCat("/proc/self/task/", dcfs::syscalls::getpid(), "/children"),
      R_OK);
}

// compaction: /proc/sys/vm/compact_memory is there for the one that triggers
// it.
absl::Status CheckCompaction() {
  RETURN_IF_ERROR(MountPseudo("proc", "/proc"));
  return dcfs::Access("/proc/sys/vm/compact_memory", W_OK);
}

// rseq: rseq(2) exists; an unregistering call with no area answers EINVAL,
// where a kernel without it answers ENOSYS.
absl::Status CheckRseq() {
  constexpr int kUnregister = 1;  // RSEQ_FLAG_UNREGISTER, <linux/rseq.h>
  absl::Status unregistered = dcfs::Rseq(nullptr, 0, kUnregister, 0);
  if (absl::IsUnimplemented(unregistered)) return unregistered;
  return absl::OkStatus();
}

// module_loop: the loop driver makes a device (/dev/loop-control) and backs
// it with a file of the guest's root, which an initramfs lets us write.
absl::Status CheckLoop() {
  constexpr size_t kImageBytes = 4096;
  RETURN_IF_ERROR(MountPseudo("devtmpfs", "/dev"));
  ASSIGN_OR_RETURN(dcfs::FileDescriptor control,
                   dcfs::syscalls::open("/dev/loop-control", O_RDWR));
  ASSIGN_OR_RETURN(int number,
                   dcfs::syscalls::ioctl<LOOP_CTL_GET_FREE>(control));
  RETURN_IF_ERROR(
      dcfs::WriteStringToFile("/loop.img", std::string(kImageBytes, '\0')));
  ASSIGN_OR_RETURN(dcfs::FileDescriptor image,
                   dcfs::syscalls::open("/loop.img", O_RDWR));
  ASSIGN_OR_RETURN(
      dcfs::FileDescriptor loop,
      dcfs::syscalls::open(absl::StrCat("/dev/loop", number), O_RDWR));
  loop_config config = {};
  RETURN_IF_ERROR(dcfs::ConfigureLoopDevice(loop, config, image));
  return dcfs::syscalls::ioctl<LOOP_CLR_FD>(loop, 0).status();
}

// module_overlay: an overlay mounts over directories of a tmpfs.
absl::Status CheckOverlay() {
  RETURN_IF_ERROR(MountPseudo("tmpfs", "/mnt"));
  for (std::string_view directory :
       {"/mnt/lower", "/mnt/upper", "/mnt/work", "/mnt/merged"}) {
    RETURN_IF_ERROR(MakeDirectory(directory));
  }
  return dcfs::syscalls::mount(
      "overlay", "/mnt/merged", "overlay", 0,
      "lowerdir=/mnt/lower,upperdir=/mnt/upper,workdir=/mnt/work");
}

// A file system the kernel has registered, as /proc/filesystems lists it.
absl::Status CheckFilesystem(std::string_view name) {
  RETURN_IF_ERROR(MountPseudo("proc", "/proc"));
  ASSIGN_OR_RETURN(std::string listed,
                   dcfs::ReadFileToString("/proc/filesystems"));
  if (!absl::StrContains(listed, absl::StrCat("\t", name, "\n"))) {
    return absl::NotFoundError(
        absl::StrCat(name, " is not in /proc/filesystems"));
  }
  return absl::OkStatus();
}
absl::Status CheckBtrfs() { return CheckFilesystem("btrfs"); }
absl::Status CheckXfs() { return CheckFilesystem("xfs"); }

// A device-mapper target the kernel lists (DM_LIST_VERSIONS on the control
// device needs no disk).
absl::Status CheckDmTarget(std::string_view target) {
  constexpr size_t kTargetsBytes = 16384;
  struct DmList {
    dm_ioctl header;
    std::array<char, kTargetsBytes> targets;
  };
  RETURN_IF_ERROR(MountPseudo("devtmpfs", "/dev"));
  ASSIGN_OR_RETURN(dcfs::FileDescriptor control,
                   dcfs::syscalls::open("/dev/mapper/control", O_RDWR));
  DmList list = {};
  list.header.version[0] = DM_VERSION_MAJOR;
  list.header.version[1] = DM_VERSION_MINOR;
  list.header.version[2] = DM_VERSION_PATCHLEVEL;
  list.header.data_size = sizeof(list);
  list.header.data_start = offsetof(DmList, targets);
  RETURN_IF_ERROR(
      dcfs::syscalls::ioctl<DM_LIST_VERSIONS>(control, &list.header).status());
  size_t offset = 0;
  while (offset + sizeof(dm_target_versions) < list.targets.size()) {
    std::span<const char> rest =
        std::span<const char>(list.targets).subspan(offset);
    auto entry = dcfs::Load<dm_target_versions>(rest);
    std::span<const char> field =
        rest.subspan(offsetof(dm_target_versions, name));
    std::string_view name(field.begin(), std::ranges::find(field, '\0'));
    if (name == target) return absl::OkStatus();
    if (entry.next == 0) break;
    offset += entry.next;
  }
  return absl::NotFoundError(
      absl::StrCat("device-mapper target ", target, " is not listed"));
}
absl::Status CheckDmDelay() { return CheckDmTarget("delay"); }
absl::Status CheckDmFlakey() { return CheckDmTarget("flakey"); }
absl::Status CheckDmLogWrites() { return CheckDmTarget("log-writes"); }
absl::Status CheckDmSnapshot() { return CheckDmTarget("snapshot"); }

// A file of sysfs is there: the kernel registers it only when its option is
// on (a module parameter, an ext4 feature).
absl::Status CheckSysfsFile(std::string_view path) {
  RETURN_IF_ERROR(MountPseudo("sysfs", "/sys"));
  return dcfs::Access(path, R_OK);
}

// thp: the sysfs file xfstests' _require_thp looks for exists only with
// TRANSPARENT_HUGEPAGE and reads "always [madvise] never" (the row asks for
// MADVISE, not the choice's default ALWAYS: every guest's anonymous memory
// would get huge pages); /proc/meminfo has the Hugepagesize: line that
// get_hugepage_size reads only with HUGETLB_PAGE, which HUGETLBFS turns on
// (mm/hugetlb.c:hugetlb_report_meminfo). Under 512 MiB the kernel starts
// with huge pages off whatever the .config says (mm/huge_memory.c:
// hugepage_init), so qemu_boot_test gives this check more memory.
absl::Status CheckThp() {
  constexpr std::string_view kEnabled =
      "/sys/kernel/mm/transparent_hugepage/enabled";
  RETURN_IF_ERROR(CheckSysfsFile(kEnabled));
  ASSIGN_OR_RETURN(std::string enabled, dcfs::ReadFileToString(kEnabled));
  if (!absl::StrContains(enabled, "[madvise]")) {
    return absl::FailedPreconditionError(
        absl::StrCat(kEnabled, " reads ", enabled, ", not [madvise]"));
  }
  RETURN_IF_ERROR(MountPseudo("proc", "/proc"));
  ASSIGN_OR_RETURN(std::string meminfo,
                   dcfs::ReadFileToString("/proc/meminfo"));
  if (!absl::StrContains(meminfo, "Hugepagesize:")) {
    return absl::NotFoundError("/proc/meminfo has no Hugepagesize: line");
  }
  return absl::OkStatus();
}

// fuse_io_uring: fs/fuse/dev_uring.c registers the module parameter
// enable_uring only with CONFIG_FUSE_IO_URING (Linux 6.18).
absl::Status CheckFuseIoUring() {
  return CheckSysfsFile("/sys/module/fuse/parameters/enable_uring");
}

// fscrypt and unicode: fs/ext4/sysfs.c lists the features encryption (under
// CONFIG_FS_ENCRYPTION) and casefold (under CONFIG_UNICODE) (Linux 6.18).
absl::Status CheckFscrypt() {
  return CheckSysfsFile("/sys/fs/ext4/features/encryption");
}
absl::Status CheckUnicode() {
  return CheckSysfsFile("/sys/fs/ext4/features/casefold");
}

// fuse_passthrough: a FUSE mount on /dev/fuse sends FUSE_INIT, and the
// kernel offers FUSE_PASSTHROUGH in its flags only with
// CONFIG_FUSE_PASSTHROUGH (fs/fuse/inode.c:fuse_send_init, Linux 6.18). The
// request is read and the connection dropped, which aborts the mount: it
// cannot hang.
absl::Status CheckFusePassthrough() {
  // The buffer of a read of /dev/fuse is at least FUSE_MIN_READ_BUFFER and
  // the largest write the connection allows.
  constexpr size_t kKibibyte = 1024;
  constexpr size_t kMebibyte = kKibibyte * kKibibyte;
  constexpr size_t kReadBytes = 2 * kMebibyte;
  RETURN_IF_ERROR(MountPseudo("devtmpfs", "/dev"));
  RETURN_IF_ERROR(MakeDirectory("/fuse"));
  ASSIGN_OR_RETURN(dcfs::FileDescriptor device,
                   dcfs::syscalls::open("/dev/fuse", O_RDWR));
  std::string data = dcfs::FuseMountData(device);
  RETURN_IF_ERROR(
      dcfs::syscalls::mount("fuse", "/fuse", "fuse", 0, data.c_str()));
  std::vector<char> request(kReadBytes);
  absl::StatusOr<size_t> read =
      dcfs::syscalls::read(device, request.data(), request.size());
  RETURN_IF_ERROR(dcfs::syscalls::close(std::move(device)));
  (void)dcfs::syscalls::umount2("/fuse", MNT_DETACH);
  RETURN_IF_ERROR(read.status());
  fuse_in_header header = {};
  fuse_init_in init = {};
  if (*read < sizeof(header) + sizeof(init)) {
    return absl::InternalError("the first FUSE request is too short");
  }
  std::span<const char> bytes(request);
  header = dcfs::Load<fuse_in_header>(bytes);
  init = dcfs::Load<fuse_init_in>(bytes.subspan(sizeof(header)));
  if (header.opcode != FUSE_INIT) {
    return absl::InternalError("the first FUSE request is not FUSE_INIT");
  }
  constexpr int kFlags2Shift = 32;  // fuse_init_in: flags2 is the high half
  uint64_t flags =
      init.flags | (static_cast<uint64_t>(init.flags2) << kFlags2Shift);
  if ((flags & FUSE_PASSTHROUGH) == 0) {
    return absl::NotFoundError("FUSE_INIT does not offer FUSE_PASSTHROUGH");
  }
  return absl::OkStatus();
}

// The minor of the series that adds FUSE_IO_URING.
constexpr int kLinux618 = 18;

// Whether the release ("6.18.68") is Linux 6 of minor `since` or later.
bool ReleaseHas(std::string_view release, int since) {
  constexpr size_t kReleaseParts = 2;  // major and minor, then the rest
  constexpr int kMajor = 6;
  std::vector<std::string_view> parts = absl::StrSplit(release, '.');
  int major = 0;
  int minor = 0;
  return parts.size() >= kReleaseParts && absl::SimpleAtoi(parts[0], &major) &&
         absl::SimpleAtoi(parts[1], &minor) &&
         (major > kMajor || (major == kMajor && minor >= since));
}

// Every need the kernels provide (third_party/linux/qemu/provides.txt) that
// a program of the guest can check at runtime, as a fact of what the need is
// for rather than of the .config: a kernel that has the options of a row may
// still not work (F1338: no tracefs). An entry here is all it takes to check
// one more need, given that qemu_boot_test.cc finds it in provides.txt and
// expects `works` of it; the need is printed in capitals.
struct NeedCheck {
  std::string_view name;
  Check check;
  // The first minor of Linux 6 that provides the need (provides_6_18.txt
  // lists those of 18), 0 for all.
  int since_minor = 0;
  // A path that exists only in a kernel that has the need's options, for a
  // need that only some kernels provide (provides_failslab.txt): the check
  // runs where the path is. A kernel that provides the need without the path
  // prints no line, which the boot test reports (a provided need with no
  // check). Empty for a need every kernel provides.
  std::string_view only_with = {};
};
constexpr NeedCheck kNeedChecks[] = {
    {.name = "AIO", .check = CheckAio},
    {.name = "CACHESTAT", .check = CheckCachestat},
    {.name = "COMPACTION", .check = CheckCompaction},
    {.name = "CROSS_MEMORY_ATTACH", .check = CheckCrossMemoryAttach},
    {.name = "FAIL_ALLOC",
     .check = CheckFailAlloc,
     .only_with = "/sys/kernel/debug/failslab"},
    {.name = "FSCRYPT", .check = CheckFscrypt},
    {.name = "FUSE_IO_URING",
     .check = CheckFuseIoUring,
     .since_minor = kLinux618},
    {.name = "FUSE_PASSTHROUGH", .check = CheckFusePassthrough},
#ifdef __x86_64__
    {.name = "IA32_EMULATION", .check = CheckIa32Emulation},
#endif
    {.name = "KPROBES", .check = CheckKprobes},
    {.name = "SHRINKER_DEBUG",
     .check = CheckShrinkerDebug,
     .only_with = "/sys/kernel/debug/shrinker"},
    {.name = "MODULE_BTRFS", .check = CheckBtrfs},
    {.name = "MODULE_DM_DELAY", .check = CheckDmDelay},
    {.name = "MODULE_DM_FLAKEY", .check = CheckDmFlakey},
    {.name = "MODULE_DM_LOG_WRITES", .check = CheckDmLogWrites},
    {.name = "MODULE_DM_SNAPSHOT", .check = CheckDmSnapshot},
    {.name = "MODULE_LOOP", .check = CheckLoop},
    {.name = "MODULE_OVERLAY", .check = CheckOverlay},
    {.name = "MODULE_XFS", .check = CheckXfs},
    {.name = "PROC_CHILDREN", .check = CheckProcChildren},
    {.name = "RSEQ", .check = CheckRseq},
    {.name = "THP", .check = CheckThp},
    {.name = "UNICODE", .check = CheckUnicode},
};

}  // namespace

int main() {
  absl::StatusOr<dcfs::FileDescriptor> console = OpenConsole();
  if (!console.ok()) return 1;
  absl::StatusOr<utsname> name = dcfs::syscalls::uname();
  if (!name.ok()) {
    absl::PrintF("uname: %v\n", name.status());
    return 1;
  }
  absl::PrintF("QEMU-BOOT-RELEASE [%s]\n", name->release);
  absl::PrintF("QEMU-BOOT-BTF [%s]\n", HasBtf() ? "present" : "absent");
  // debugfs, where the kernel has it: what the needs that only some kernels
  // provide look for (only_with) is in it.
  if (MountPseudo("sysfs", "/sys").ok() &&
      dcfs::Access("/sys/kernel/debug", F_OK).ok()) {
    absl::Status debugfs = MountPseudo("debugfs", "/sys/kernel/debug");
    if (!debugfs.ok()) {
      absl::PrintF("QEMU-BOOT-DEBUGFS [%s]\n", debugfs.ToString());
    }
  }
  for (const NeedCheck &need : kNeedChecks) {
    if (!ReleaseHas(name->release, need.since_minor)) continue;
    if (!need.only_with.empty() && !dcfs::Access(need.only_with, F_OK).ok()) {
      continue;
    }
    absl::Status status = need.check();
    absl::PrintF("QEMU-BOOT-NEED-%s [%s]\n", need.name,
                 status.ok() ? "works" : status.ToString());
  }
  absl::PrintF("QEMU-BOOT-USERSPACE\n");
  (void)std::fflush(stdout);
  dcfs::syscalls::sync();
  absl::Status rebooted = dcfs::Reboot(RB_AUTOBOOT);
  absl::PrintF("reboot: %v\n", rebooted);
  return 1;
}
