// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_CTHON04_TEST_H_
#define TEST_QEMU_GUEST_CTHON04_TEST_H_

// One cell of the planned cthon04 lock catalogue: one numbered lock test of the
// lock/tlock.c on one mount, run in this one guest on the plain backing and
// then through dcfs, so a failure of the server stack (knfsd, lockd, statd)
// can be told from one of ours. What each test asserts, and the locking
// reasoning, are third_party/cthon04/README.md. A target runs one cell, one
// test here, named by its --gtest_filter. The NFS userland and the three tlock
// builds are in the Debian image the target attaches (qemu_cc_test's rootfs),
// which this test mounts and runs them chrooted in; dcfs and this binary run
// from the initramfs, which holds their libraries under every build, sanitizers
// included (qemu_cc_test.bzl's fully_static_link note).
#include <fcntl.h>  // also mode_t and pid_t, as POSIX has it define them
// include-cleaner looks for SIGTERM in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <signal.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/poll.h>
#include <sys/socket.h>

#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/ret_check.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/error_lines.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {

using ::absl_testing::IsOk;
using ::testing::IsEmpty;

// Where this test mounts the Debian image; the paths below without it are
// paths in the image, as the chrooted programs see them.
constexpr std::string_view kDebian = "/debian";
constexpr std::string_view kSrc = "/src";  // the backing (the test's disk)
constexpr std::string_view kMnt = "/mnt";  // the dcfs mount
constexpr std::string_view kNfs = "/nfs";  // the NFS client's mount
constexpr std::string_view kRpcPipefs = "/var/lib/nfs/rpc_pipefs";
// The chroot(8) of the initramfs's busybox (guest/init installs its applets
// in /bin).
constexpr std::string_view kChroot = "/bin/chroot";

inline std::string Outside(std::string_view in_debian) {
  return absl::StrCat(kDebian, in_debian);
}

// Runs `argv` (argv[0] a path in the image) chrooted in the Debian image and
// waits for it; its output is the test's. An error names the command and how
// it ended.
inline absl::Status InDebian(std::vector<std::string> argv) {
  argv.insert(argv.begin(), {std::string(kChroot), std::string(kDebian)});
  return RunCommand(argv);
}

inline std::vector<std::string> Command(std::string program,
                                        std::vector<std::string> args) {
  args.insert(args.begin(), std::move(program));
  return args;
}

// A program run chrooted in the Debian image as this test's child, its output
// the test's, for a daemon that stays in the foreground: held by a pidfd,
// SIGTERMed through it and reaped when destroyed.
class Background {
 public:
  // `stop_signal` ends the program when this is destroyed. SIGTERM, unless
  // the program's SIGTERM handler cannot be relied on to return.
  static absl::StatusOr<std::unique_ptr<Background> absl_nonnull> Start(
      std::vector<std::string> argv, int stop_signal = SIGTERM) {
    argv.insert(argv.begin(), {std::string(kChroot), std::string(kDebian)});
    return Fork(
        [&] {
          syscalls::execv(kChroot, argv).IgnoreError();
          syscalls::_exit(kExitExecFailed);
        },
        argv[2], stop_signal);
  }

  // The same owning spawn path for an in-process child, so readiness tests
  // can send one notification and block on a socket without guest shell.
  static absl::StatusOr<std::unique_ptr<Background> absl_nonnull> Fork(
      absl::FunctionRef<void()> child, std::string program,
      int stop_signal = SIGTERM) {
    ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
    if (pid == 0) {
      child();
      syscalls::_exit(0);
    }
    // The child is not reaped before the destructor, so the pid names it
    // until then and pidfd_open cannot open another process.
    absl::StatusOr<FileDescriptor> pidfd = syscalls::pidfd_open(pid);
    if (!pidfd.ok()) {
      // Without a pidfd the pid is the only handle left to stop the child.
      syscalls::kill(pid, SIGKILL).IgnoreError();
      int wait_status = 0;
      syscalls::waitpid(pid, &wait_status, 0).IgnoreError();
      return pidfd.status();
    }
    return std::unique_ptr<Background>(new Background(
        pid, *std::move(pidfd), std::move(program), stop_signal));
  }

  // sd_notify(3): READY=1 on NOTIFY_SOCKET marks completed startup. Also
  // watch the child so exec/startup failure cannot strand the notification
  // wait. Neither event depends on a timeout or a polling retry.
  absl::Status AwaitReady(const FileDescriptor &notification) const {
    std::array<syscalls::PollEntry, 2> events = {
        syscalls::PollEntry{.fd = notification, .events = POLLIN},
        syscalls::PollEntry{.fd = pidfd_, .events = POLLIN}};
    RETURN_IF_ERROR(syscalls::poll(events, absl::InfiniteDuration()).status());
    RET_CHECK_EQ(events[1].revents, 0) << program_ << " exited before READY=1";
    RET_CHECK_EQ(events[0].revents, POLLIN);

    constexpr std::string_view kReady = "READY=1";
    char state[kReady.size() + 1];  // detect an unexpected extra byte too
    ASSIGN_OR_RETURN(size_t size,
                     backing::BackingRead(notification, state, sizeof(state)));
    RET_CHECK_EQ(std::string_view(state, size), kReady);
    return absl::OkStatus();
  }

  // NOLINTNEXTLINE(bugprone-exception-escape): dcfs does not use exceptions
  ~Background() {
    if (absl::Status s = syscalls::pidfd_send_signal(pidfd_, stop_signal_);
        !s.ok()) {
      LOG(ERROR) << "Stopping " << program_ << ": " << s;
    }
    // The pidfd polls readable once the child has exited (pidfd_open(2)).
    if (absl::Status s = syscalls::poll(pidfd_, POLLIN, -1).status(); !s.ok()) {
      LOG(ERROR) << "Waiting for " << program_ << ": " << s;
    }
    // waitpid takes the pid, the only form syscalls' reaping calls take.
    int wait_status = 0;
    if (absl::Status s = syscalls::waitpid(pid_, &wait_status, 0).status();
        !s.ok()) {
      LOG(ERROR) << "Reaping " << program_ << ": " << s;
    }
  }
  Background(const Background &) = delete;
  Background &operator=(const Background &) = delete;
  Background(Background &&) = delete;
  Background &operator=(Background &&) = delete;

 private:
  Background(pid_t pid, FileDescriptor pidfd, std::string program,
             int stop_signal)
      : pid_(pid),
        pidfd_(std::move(pidfd)),
        program_(std::move(program)),
        stop_signal_(stop_signal) {}

  pid_t pid_;  // for waitpid only
  FileDescriptor pidfd_;
  std::string program_;
  int stop_signal_;
};

inline absl::StatusOr<std::unique_ptr<Background> absl_nonnull> StartRpcbind() {
  // rpcbind 1.2.6-6 src/rpcbind.c:main sends READY=1 after network_init,
  // including with -f. Its Debian rpcbind.service uses Type=notify.
  // sd_notify(3) addresses a Unix datagram socket through NOTIFY_SOCKET.
  constexpr char kNotification[] = "/run/cthon04-rpcbind-ready";
  std::string outside = Outside(kNotification);
  ASSIGN_OR_RETURN(FileDescriptor socket, BoundUnixDatagramSocket(outside));
  absl::Cleanup remove_socket = [&] {
    EXPECT_THAT(backing::BackingUnlinkat(DirFd::Cwd(), outside, 0), IsOk());
  };
  // rpcbind notifies after dropping to _rpc, so it needs write permission.
  RETURN_IF_ERROR(backing::BackingFchmodat(DirFd::Cwd(), outside, 0666, 0));

  ASSIGN_OR_RETURN(
      auto rpcbind,
      Background::Start({"/usr/bin/env",
                         absl::StrCat("NOTIFY_SOCKET=", kNotification),
                         "/sbin/rpcbind", "-f"}));
  RETURN_IF_ERROR(rpcbind->AwaitReady(socket));
  return rpcbind;
}

// The device of the Debian image: run-qemu.sh --rootfs attaches it and names
// it as dcfs_rootfs= on the kernel command line.
inline absl::StatusOr<std::string> RootfsDevice() {
  ASSIGN_OR_RETURN(std::string cmdline, ReadFileToString("/proc/cmdline"));
  for (std::string_view word :
       absl::StrSplit(cmdline, absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    if (absl::ConsumePrefix(&word, "dcfs_rootfs=")) return std::string(word);
  }
  return NotFoundErrorBuilder()
         << "No dcfs_rootfs= on the kernel command line: " << cmdline;
}

// Mounts the Debian image at kDebian as guest/init's dcfs_rootfs= branch does
// for a guest script (the image, then /proc, /sys and /dev bound over it),
// binds the test's disk at kSrc in it with the test directory "t" made before
// dcfs mounts, so both variants work in a directory of the same name, and
// brings the loopback interface up, which the NFS cells mount over.
inline absl::Status EnterDebian() {
  ASSIGN_OR_RETURN(std::string device, RootfsDevice());
  RETURN_IF_ERROR(Mkdir(kDebian));
  absl::Cleanup remove_root = [] {
    EXPECT_THAT(backing::BackingUnlinkat(DirFd::Cwd(), kDebian, AT_REMOVEDIR),
                IsOk());
  };

  RETURN_IF_ERROR(
      backing::BackingMount(device.c_str(), kDebian, "ext4", 0, nullptr));
  absl::Cleanup unmount_root = [] {
    EXPECT_THAT(backing::BackingUmount2(kDebian, 0), IsOk());
  };

  RETURN_IF_ERROR(backing::BackingMount("/proc", Outside("/proc"), nullptr,
                                        MS_BIND, nullptr));
  absl::Cleanup unmount_proc = [] {
    EXPECT_THAT(backing::BackingUmount2(Outside("/proc"), 0), IsOk());
  };

  RETURN_IF_ERROR(backing::BackingMount("/sys", Outside("/sys"), nullptr,
                                        MS_BIND, nullptr));
  absl::Cleanup unmount_sys = [] {
    EXPECT_THAT(backing::BackingUmount2(Outside("/sys"), 0), IsOk());
  };

  RETURN_IF_ERROR(backing::BackingMount("/dev", Outside("/dev"), nullptr,
                                        MS_BIND, nullptr));
  absl::Cleanup unmount_dev = [] {
    EXPECT_THAT(backing::BackingUmount2(Outside("/dev"), 0), IsOk());
  };

  RETURN_IF_ERROR(Mkdir(Outside(kSrc)));
  absl::Cleanup remove_src = [] {
    EXPECT_THAT(
        backing::BackingUnlinkat(DirFd::Cwd(), Outside(kSrc), AT_REMOVEDIR),
        IsOk());
  };

  RETURN_IF_ERROR(Mkdir(Outside(kMnt)));
  absl::Cleanup remove_mnt = [] {
    EXPECT_THAT(
        backing::BackingUnlinkat(DirFd::Cwd(), Outside(kMnt), AT_REMOVEDIR),
        IsOk());
  };

  RETURN_IF_ERROR(Mkdir(Outside(kNfs)));
  absl::Cleanup remove_nfs = [] {
    EXPECT_THAT(
        backing::BackingUnlinkat(DirFd::Cwd(), Outside(kNfs), AT_REMOVEDIR),
        IsOk());
  };

  RETURN_IF_ERROR(backing::BackingMount(TestTmp().c_str(), Outside(kSrc),
                                        nullptr, MS_BIND, nullptr));
  absl::Cleanup unmount_src = [] {
    EXPECT_THAT(backing::BackingUmount2(Outside(kSrc), 0), IsOk());
  };

  std::string test_dir = Outside(absl::StrCat(kSrc, "/t"));
  RETURN_IF_ERROR(Mkdir(test_dir));
  // This is in the backing, so remove it before undoing the src bind.
  absl::Cleanup remove_test_dir = [&] {
    EXPECT_THAT(backing::BackingUnlinkat(DirFd::Cwd(), test_dir, AT_REMOVEDIR),
                IsOk());
  };

  RETURN_IF_ERROR(RunCommand({"/bin/ip", "link", "set", "lo", "up"}));

  std::move(remove_test_dir).Cancel();
  std::move(unmount_src).Cancel();
  std::move(remove_nfs).Cancel();
  std::move(remove_mnt).Cancel();
  std::move(remove_src).Cancel();
  std::move(unmount_dev).Cancel();
  std::move(unmount_sys).Cancel();
  std::move(unmount_proc).Cancel();
  std::move(unmount_root).Cancel();
  std::move(remove_root).Cancel();
  return absl::OkStatus();
}

// Adds the user _rpc: the image has no /etc/passwd
// (third_party/debian/scripts/ownership_test.sh). Both NFS cells failed in
// rpc.nfsd without this line among other setup changes. The need for the
// line is a hypothesis: no run isolates it. The file is
// created, not appended to, so an image that gains one fails here rather
// than losing its other users.
inline absl::Status AddRpcUser() {
  // uid 100 and gid 65534 are what the image's rpcbind (Debian 1.2.6-6+b1)
  // gets on a fresh system: its postinst runs `adduser --system ... _rpc`,
  // which takes the first free uid from FIRST_SYSTEM_UID, 100 by default, and
  // the group nogroup (adduser(8), adduser 3.134); nogroup is gid 65534
  // (/usr/share/base-passwd/group.master, base-passwd 3.6.3).
  constexpr std::string_view kLine = "_rpc:x:100:65534::/:/bin/false\n";
  constexpr mode_t kPasswdMode = 0644;  // passwd(5)'s, world-readable
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      backing::BackingOpenat(DirFd::Cwd(), Outside("/etc/passwd"),
                             O_WRONLY | O_CREAT | O_EXCL, kPasswdMode));
  absl::Cleanup remove_passwd = [] {
    EXPECT_THAT(
        backing::BackingUnlinkat(DirFd::Cwd(), Outside("/etc/passwd"), 0),
        IsOk());
  };

  ASSIGN_OR_RETURN(size_t written,
                   backing::BackingWrite(fd, kLine.data(), kLine.size()));
  RET_CHECK_EQ(written, kLine.size()) << "a short write of /etc/passwd";
  std::move(remove_passwd).Cancel();
  return absl::OkStatus();
}

// A cell chooses its serving path once so both backing variants use the
// same interface, whether the test directory is local or NFS-mounted.
class Serving {
 public:
  Serving() = default;
  virtual ~Serving() = default;
  Serving(const Serving &) = delete;
  Serving &operator=(const Serving &) = delete;
  Serving(Serving &&) = delete;
  Serving &operator=(Serving &&) = delete;

  virtual absl::StatusOr<std::string> Serve(std::string_view dir, int fsid) = 0;
  virtual absl::Status Unserve(std::string_view dir) = 0;
};

class LocalServing : public Serving {
 public:
  absl::StatusOr<std::string> Serve(std::string_view dir,
                                    int /*fsid*/) override {
    return absl::StrCat(dir, "/t");
  }

  absl::Status Unserve(std::string_view /*dir*/) override {
    return absl::OkStatus();
  }
};

class NfsServing : public Serving {
 public:
  explicit NfsServing(NfsVersion version) : version_(version) {}

  // NOLINTNEXTLINE(bugprone-exception-escape): dcfs does not use exceptions
  ~NfsServing() override {
    if (mounted_) {
      EXPECT_THAT(InDebian({"/bin/umount", "-f", std::string(kNfs)}), IsOk());
    }
  }
  NfsServing(const NfsServing &) = delete;
  NfsServing &operator=(const NfsServing &) = delete;
  NfsServing(NfsServing &&) = delete;
  NfsServing &operator=(NfsServing &&) = delete;

  // The export names its file system by fsid: exports(5), nfs-utils 2.6.2,
  // asks for it when a file system has no UUID and is not on a device, as
  // dcfs's FUSE mount is not; the plain export is named the same way.
  absl::StatusOr<std::string> Serve(std::string_view dir, int fsid) override {
    std::string export_path = absl::StrCat("127.0.0.1:", dir);
    RETURN_IF_ERROR(InDebian(
        {"/usr/sbin/exportfs", "-o",
         absl::StrCat("rw,fsid=", fsid, ",no_subtree_check,no_root_squash"),
         export_path}));
    absl::Cleanup unexport = [&] {
      EXPECT_THAT(InDebian({"/usr/sbin/exportfs", "-u", export_path}), IsOk());
    };

    // Locking stays on: the cells test locks, on the same NFSv4.0 mount
    // guest/nfs.sh uses, not 4.1 or 4.2
    // (third_party/cthon04/README.md's locking reasoning).
    RETURN_IF_ERROR(InDebian(
        Command("/bin/mount", NfsMountArgs(version_, export_path, kNfs))));
    absl::Cleanup unmount = [] {
      EXPECT_THAT(InDebian({"/bin/umount", std::string(kNfs)}), IsOk());
    };
    mounted_ = true;

    std::move(unmount).Cancel();
    std::move(unexport).Cancel();
    return absl::StrCat(kNfs, "/t");
  }

  absl::Status Unserve(std::string_view dir) override {
    RETURN_IF_ERROR(InDebian({"/bin/umount", std::string(kNfs)}));
    mounted_ = false;

    return InDebian(
        {"/usr/sbin/exportfs", "-u", absl::StrCat("127.0.0.1:", dir)});
  }

 private:
  NfsVersion version_;
  bool mounted_ = false;
};

class Cthon04Test : public testing::Test {
 protected:
  // The cell: lock test `test` of tlock.c, run on the backing and through
  // dcfs, each directly (no `version`) or over a loopback NFS mount of
  // `version`.
  void RunCell(int test, std::optional<NfsVersion> version) {
    ASSERT_THAT(EnterDebian(), IsOk());
    if (version.has_value()) {
      ASSERT_THAT(StartServer(*version), IsOk());
      serving_ = std::make_unique<NfsServing>(*version);
    } else {
      serving_ = std::make_unique<LocalServing>();
    }

    ASSERT_OK_AND_ASSIGN(std::string plain, serving_->Serve(kSrc, 1));
    ExpectLockTestPasses(test, "plain", plain);
    ASSERT_THAT(serving_->Unserve(kSrc), IsOk());

    // The plain phase is over, its export gone and nfsd stopped (it keeps
    // references to what it exported after the unexport), before dcfs is
    // mounted on the backing; nfsd is started again for the dcfs phase.
    ASSERT_THAT(StopNfsd(), IsOk());
    ASSERT_THAT(StartDcfs(), IsOk());
    if (version.has_value()) ASSERT_THAT(StartNfsdThreads(*version), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string through_dcfs, serving_->Serve(kMnt, 2));
    ExpectLockTestPasses(test, "dcfs", through_dcfs);

    // dcfs's exit is judged: it is still running when the cell is done, and
    // it exits 0 on its unmount; and it logged nothing at the error severity.
    ASSERT_THAT(dcfs_->Alive(), IsOk());
    ASSERT_THAT(serving_->Unserve(kMnt), IsOk());
    // nfsd keeps files of the export open after the unexport; the mount
    // is busy until it is stopped.
    ASSERT_THAT(StopNfsd(), IsOk());
    ASSERT_THAT(dcfs_->Unmount(), IsOk());
    ASSERT_OK_AND_ASSIGN(std::string log, dcfs_->Log());
    EXPECT_THAT(ErrorLines(log), IsEmpty());
  }

  // What nothing in the guest sets up (no systemd) and nfsd needs, then the
  // daemons, with only `version` on, for nfsd and for mountd. guest/nfs.sh's
  // comments explain rpcbind, idmapd, nfsd and mountd; here rpcbind stays
  // in the foreground too. rpc.statd is this test's own: nfs.sh serves only
  // NFSv4, while an NFSv3 client's lock asks statd to monitor the server and
  // fails with ENOLCK when it cannot (fs/lockd/clntproc.c:nlmclnt_lock, Linux
  // v6.18.0).
  absl::Status StartServer(NfsVersion version) {
    RETURN_IF_ERROR(AddRpcUser());
    absl::Cleanup remove_passwd = [] {
      EXPECT_THAT(
          backing::BackingUnlinkat(DirFd::Cwd(), Outside("/etc/passwd"), 0),
          IsOk());
    };

    RETURN_IF_ERROR(backing::BackingMount("nfsd", Outside("/proc/fs/nfsd"),
                                          "nfsd", 0, nullptr));
    absl::Cleanup unmount_nfsd = [] {
      EXPECT_THAT(backing::BackingUmount2(Outside("/proc/fs/nfsd"), 0), IsOk());
    };

    RETURN_IF_ERROR(Mkdir(Outside(kRpcPipefs)));
    absl::Cleanup remove_pipefs = [] {
      EXPECT_THAT(backing::BackingUnlinkat(DirFd::Cwd(), Outside(kRpcPipefs),
                                           AT_REMOVEDIR),
                  IsOk());
    };

    RETURN_IF_ERROR(backing::BackingMount("sunrpc", Outside(kRpcPipefs),
                                          "rpc_pipefs", 0, nullptr));
    absl::Cleanup unmount_pipefs = [] {
      EXPECT_THAT(backing::BackingUmount2(Outside(kRpcPipefs), 0), IsOk());
    };

    // Foreground flags: rpcbind(8) -f, Debian 1.2.6-6+b1, and
    // rpc.statd(8) -F, nfs-common 1:2.6.2-4+deb12u1. Holding the children
    // lets an error here stop them, rather than leaving detached daemons.
    ASSIGN_OR_RETURN(rpcbind_, StartRpcbind());
    absl::Cleanup stop_rpcbind = [&] { rpcbind_.reset(); };

    ASSIGN_OR_RETURN(statd_, Background::Start({"/sbin/rpc.statd", "-F"}));
    absl::Cleanup stop_statd = [&] { statd_.reset(); };

    ASSIGN_OR_RETURN(idmapd_,
                     Background::Start({"/usr/sbin/rpc.idmapd", "-f"}));
    absl::Cleanup stop_idmapd = [&] { idmapd_.reset(); };

    RETURN_IF_ERROR(StartNfsdThreads(version));
    absl::Cleanup stop_nfsd = [&] {
      EXPECT_THAT(InDebian({"/usr/sbin/rpc.nfsd", "0"}), IsOk());
      nfsd_started_ = false;
    };

    ASSIGN_OR_RETURN(mountd_, StartMountd(version));
    absl::Cleanup stop_mountd = [&] { mountd_.reset(); };

    std::move(stop_mountd).Cancel();
    std::move(stop_nfsd).Cancel();
    std::move(stop_idmapd).Cancel();
    std::move(stop_statd).Cancel();
    std::move(stop_rpcbind).Cancel();
    std::move(unmount_pipefs).Cancel();
    std::move(remove_pipefs).Cancel();
    std::move(unmount_nfsd).Cancel();
    std::move(remove_passwd).Cancel();
    return absl::OkStatus();
  }

  // RpcMountdArgs keeps mountd in the foreground so we own its lifetime.
  // mountd's SIGTERM handler logs and unregisters with rpcbind, which is
  // not async-signal-safe: a SIGTERM that lands while mountd is starting
  // leaves it hung in the handler, and its owner waiting for its exit
  // forever (MountdStoppedWhileItStarts). mountd sends no readiness
  // notification to wait for before stopping it, so it is stopped with
  // SIGKILL, which runs no handler.
  static absl::StatusOr<std::unique_ptr<Background> absl_nonnull> StartMountd(
      NfsVersion version) {
    return Background::Start(
        Command("/usr/sbin/rpc.mountd", RpcMountdArgs(version)), SIGKILL);
  }

  // The three builds of tlock.c that third_party/cthon04/README.md lists
  // (tlock; tlocklfs, -DLF_SUMMIT; tlock64, -DLF_SUMMIT -DLARGE_LOCKS), each
  // running lock test `test` in `dir`: the first that fails, named, is the
  // error.
  static absl::Status RunLockTest(int test, std::string_view dir) {
    for (std::string_view build : {"tlock", "tlocklfs", "tlock64"}) {
      RETURN_IF_ERROR(RunLockProgram(build, test, dir));
    }
    return absl::OkStatus();
  }

  // One build: an error naming it and how it ended (exited with the status
  // the test returns for a failed assertion; 127 if it never ran).
  static absl::Status RunLockProgram(std::string_view build, int test,
                                     std::string_view dir) {
    RETURN_IF_ERROR(InDebian({absl::StrCat("/usr/local/bin/", build), "-t",
                              absl::StrCat(test), std::string(dir)}))
        << build << " -t " << test;
    return absl::OkStatus();
  }

  static void ExpectLockTestPasses(int test, std::string_view variant,
                                   std::string_view dir) {
    EXPECT_THAT(RunLockTest(test, dir), IsOk())
        << "on the " << variant << " variant";
  }

  // Starts nfsd's threads, as StartServer does.
  absl::Status StartNfsdThreads(NfsVersion version) {
    RETURN_IF_ERROR(StartNfsd({std::string(kChroot), std::string(kDebian),
                               "/usr/sbin/rpc.nfsd"},
                              version)
                        .status());
    nfsd_started_ = true;
    return absl::OkStatus();
  }

  // The number of nfsd threads running (nfsd's control file, nfsd(7)): 0 if
  // the control file system was never mounted.
  static absl::StatusOr<int> NfsdThreads() {
    absl::StatusOr<std::string> threads =
        ReadFileToString(Outside("/proc/fs/nfsd/threads"));
    if (absl::IsNotFound(threads.status())) return 0;
    RETURN_IF_ERROR(threads.status());
    int count = 0;
    RET_CHECK(absl::SimpleAtoi(absl::StripAsciiWhitespace(*threads), &count))
        << "nfsd's thread count: " << *threads;
    return count;
  }

  // Mounts dcfs on the backing at kMnt. Refused while nfsd threads are up:
  // they could still hold the backing, which dcfs must be the only user of.
  absl::Status StartDcfs() {
    ASSIGN_OR_RETURN(int threads, NfsdThreads());
    if (threads != 0) {
      return FailedPreconditionErrorBuilder()
             << "dcfs would be mounted on the backing while " << threads
             << " nfsd threads are running";
    }
    ASSIGN_OR_RETURN(dcfs_, DcfsMount::Start({.source = Outside(kSrc),
                                              .mountpoint = Outside(kMnt),
                                              .cache_db = "/cache/dcfs.db"}));
    return absl::OkStatus();
  }

  // Unexports everything and stops nfsd, if StartServer started it.
  absl::Status StopNfsd() {
    if (!nfsd_started_) return absl::OkStatus();
    nfsd_started_ = false;
    // Both run, whatever the first did.
    absl::Status unexported = InDebian({"/usr/sbin/exportfs", "-ua"});
    absl::Status stopped = InDebian({"/usr/sbin/rpc.nfsd", "0"});
    return unexported.ok() ? stopped : unexported;
  }

  // Takes each piece down whatever the one before it did: the NFS client
  // mount, the exports, nfsd, dcfs and the userland daemons. On a failure,
  // dcfs's output first.
  void TearDown() override {
    if (HasFailure() && dcfs_ != nullptr) {
      absl::StatusOr<std::string> log = dcfs_->Log();
      LOG(INFO) << "dcfs's output: "
                << (log.ok() ? *log : absl::StrCat(log.status()));
    }
    serving_.reset();
    EXPECT_THAT(StopNfsd(), IsOk());
    dcfs_.reset();
    mountd_.reset();
    idmapd_.reset();
    statd_.reset();
    rpcbind_.reset();
  }

  std::unique_ptr<Serving> absl_nullable serving_;
  std::unique_ptr<Background> absl_nullable rpcbind_;
  std::unique_ptr<Background> absl_nullable statd_;
  std::unique_ptr<Background> absl_nullable idmapd_;
  std::unique_ptr<Background> absl_nullable mountd_;
  std::unique_ptr<DcfsMount> absl_nullable dcfs_;
  bool nfsd_started_ = false;
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_CTHON04_TEST_H_
