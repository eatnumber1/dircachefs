// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The pynfs differential runner (F1131): the design is
// third_party/pynfs/README.md ("The differential"), this file its
// mechanics. It runs in //test/qemu:pynfs_test's guest (exec'd by the thin
// glue test/qemu/guest/pynfs.sh) and, as guest/init's test itself, in
// //examples/loopback's: /dev/vdb is the ext4 backing, /opt/pynfs
// the pinned @pynfs tree with this binary and baseline.txt beside it. The
// suite is driven only through pynfs's own testserver.py, plus three short
// Python scripts this file passes to python3 -c: the XDR generation, the
// results reader and the vocabulary query (no Python file of our own; the
// one shell file, guest/pynfs.sh, is the thin glue that execs this binary).
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "absl/types/span.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "dcfs/testonly/error_lines.h"
#include "third_party/pynfs/pynfs_files.h"
#include "third_party/pynfs/pynfs_tests.h"

namespace dcfs {
namespace {

// The guest layout. vdb is the backing because the pynfs_N_test_uml targets'
// disks= name it so (the rootfs takes the next letter, vdc, and uml_runner
// formats both before the guest runs). The cache database lives on the
// rootfs's own /cache: a directory of this boot's throwaway copy of the
// image (uml_runner copies the image per boot), never the backing itself.
// The runner makes each of its directories with a plain mkdir: the copy is
// fresh, and neither the image's packages, mkrootfs.py's FIXUPS nor
// guest/init's install_dcfs_into make any of them.
constexpr char kBackingDev[] = "/dev/vdb";
constexpr char kSrc[] = "/src";
constexpr char kMnt[] = "/mnt";
constexpr char kCacheDir[] = "/cache";
constexpr char kCacheDb[] = "/cache/dcfs.db";
constexpr char kWork[] = "/tmp/pynfs";
constexpr char kSuiteRoot[] = "/opt/pynfs";
constexpr char kRunner[] = "/opt/pynfs/runner";
constexpr char kBaseline[] = "/opt/pynfs/baseline.txt";
constexpr char kTests[] = "/opt/pynfs/locking_tests.txt";
constexpr char kTestutil[] = "/usr/local/bin/testutil";
constexpr char kMountDcfs[] = "/sbin/mount.dcfs";
// rpc_pipefs's mount point: no package of the image ships it.
constexpr char kRpcPipefs[] = "/var/lib/nfs/rpc_pipefs";
// nfsd's filesystem's mount point, which the kernel's /proc always has
// (fs/proc/root.c: proc_root_init, Linux v7.3-rc7).
constexpr char kNfsdFs[] = "/proc/fs/nfsd";
// The grace-wait probe: its mount point and the directory it creates.
constexpr char kProbe[] = "/nfs-probe";
constexpr char kProbeDir[] = "/nfs-probe/grace-wait";

// bash(1), EXIT STATUS: a command that cannot run exits 126 when it is found
// but not executable and 127 when it is not found. A daemon's child that
// fails before its program runs exits with these, as bedrock::RunProgram's do.
constexpr int kExitSetupFailed = 126;
constexpr int kExitExecFailed = 127;

// knfsd's grace and lease: guest/nfs.sh's values, the kernel's defaults, 90 s
// each (fs/nfsd/nfs4state.c: nfsd4_init_leases_net, Linux v6.18). The guests
// run on a virtual clock, so waiting them out costs no wall time, and every
// lease-dependent pynfs test scales its waits off the lease_time the server
// advertises, never off a constant. v3 is off: the map covers v4 only. No
// thread count: rpc.nfsd starts its default, "By default, eight threads are
// started" (rpc.nfsd(8), nproc, of the pinned nfs-kernel-server
// 1:2.6.2-4+deb12u1).
constexpr std::string_view kNfsdArgs[] = {
    "--grace-time",     "90", "--lease-time",  "90",
    "--no-nfs-version", "3",  "--nfs-version", "4",
};
// guest/nfs.sh's export options, with insecure (pynfs's own README: the
// server under test must permit connections from high port numbers) and one
// export at a time as the v4 pseudo-root, so the suite sees the root of the
// exported filesystem.
constexpr char kExportOpts[] =
    "rw,fsid=0,no_subtree_check,no_root_squash,insecure";

// The suites, their testserver.py, and where their imports resolve from.
struct Suite {
  PynfsSuite suite;
  std::string_view dir;   // the suite root testserver.py runs from
  std::string_view libs;  // sys.path additions, comma-separated, for the reader
};
constexpr Suite kSuites[] = {
    // nfs4.0: lib/ (testmod) first, then the suite root (nfs4lib, xdrdef).
    {PynfsSuite::k40, "/opt/pynfs/nfs4.0",
     "/opt/pynfs/nfs4.0/lib,/opt/pynfs/nfs4.0"},
    // nfs4.1: its use_local.py adds the tree root, where the rpc package
    // lives; the reader needs the same two directories.
    {PynfsSuite::k41, "/opt/pynfs/nfs4.1", "/opt/pynfs/nfs4.1,/opt/pynfs"},
};

// The Python scripts the runner passes to the guest's python3 -c.

// Generates every .x file of the directories the two server suites import
// from, with the suite's own generator (xdr/xdrgen.py, whose run() writes
// <base>_const.py, <base>_type.py and <base>_pack.py beside the .x, per
// xdr/README.md) -- the same set the suites' setup.py generate steps cover.
// PLY comes from the distribution's python3-ply package; xdrlib (removed in
// Python 3.13, restored by the python3-standard-xdrlib package) backs the
// generated packers.
constexpr char kGenerate[] = R"(
import os
import sys
sys.path.insert(0, "/opt/pynfs/xdr")
import xdrgen
for d in ["nfs4.0/xdrdef", "nfs4.0/lib/rpc", "nfs4.0/lib/rpc/rpcsec",
          "nfs4.1/xdrdef", "rpc"]:
    os.chdir(os.path.join("/opt/pynfs", d))
    for f in sorted(os.listdir(".")):
        if f.endswith(".x"):
            xdrgen.run(f)
)";

// Reads a testserver results pickle back with the suite's own testmod (the
// pickle holds its Test objects) and prints one line per test: CODE, the
// outcome class, the run time in milliseconds, and the message with its
// newlines flattened (the full traceback stays in the XML file beside the
// pickle, which testserver also writes). argv: dirs, pickle. Imports and
// unpickling go to stderr: pynfs-0.5's rpc/security.py prints its missing
// gssapi diagnostic on import, and stdout must contain only result lines.
constexpr char kReadResults[] = R"(
import contextlib
import pickle
import sys
for d in sys.argv[1].split(","):
    sys.path.insert(0, d)
# Python 3.11, contextlib.redirect_stdout:
# https://docs.python.org/3.11/library/contextlib.html#contextlib.redirect_stdout
# Temporarily replaces sys.stdout process-wide, not subprocess output.
# This utility script imports and unpickles synchronously inside the block.
with contextlib.redirect_stdout(sys.stderr):
    import testmod
    with open(sys.argv[2], "rb") as fd:
        tests = pickle.load(fd)
for t in tests:
    print("%s\t%s\t%d\t%s" % (
        t.code,
        testmod.Result.outcome_names[t.result.outcome],
        int(round(t.time_taken * 1000)),
        " ".join(str(t.result.msg).split()),
    ))
)";

// Runs testserver.py's own main with one option (--showcodes or
// --showflags). main() parses sys.argv; -c cannot set sys.argv[0] the way an
// exec of the file would, so this sets the whole argv and runs the file
// through runpy. argv: the option.
constexpr char kShowVocabulary[] = R"(
import runpy
import sys
sys.argv = ["testserver.py", sys.argv[1]]
runpy.run_path("testserver.py", run_name="__main__")
)";

// Keyed by suite and code: the code spaces of the two suites overlap.
using OutcomeMap =
    absl::btree_map<std::pair<PynfsSuite, std::string>, PynfsOutcome>;

void Log(std::string_view msg) {
  absl::PrintF("pynfs_runner: %s\n", msg);
  fflush(stdout);
}

void LogCleanup(std::string_view what, const absl::Status &status) {
  if (!status.ok()) Log(absl::StrCat(what, ": ", status));
}

// The daemons' logs under kWork. The serial log is the only thing that
// leaves the guest, so a failed run prints them there.
constexpr std::string_view kDaemonLogs[] = {"dcfs.log", "mountd.log",
                                            "rpcbind.log", "idmapd.log"};

void DumpDaemonLogs() {
  for (std::string_view name : kDaemonLogs) {
    std::string path = absl::StrCat(kWork, "/", name);
    absl::StatusOr<std::string> text = ReadFileToString(path);
    // Setup failed before that daemon started.
    if (absl::IsNotFound(text.status())) continue;
    Log(absl::StrCat("--- ", path, " ---"));
    if (!text.ok()) {
      Log(absl::StrCat("unreadable: ", text.status()));
      continue;
    }
    absl::PrintF("%s", *text);
  }
  fflush(stdout);
}

// How a child ended, as an error naming `what` unless it exited 0.
absl::Status ExitedZero(std::string_view what, int wait_status) {
  if (WIFEXITED(wait_status) && WEXITSTATUS(wait_status) == 0) {
    return absl::OkStatus();
  }
  return InternalErrorBuilder()
         << what << " " << DescribeWaitStatus(wait_status);
}

// The Debian tools, each found through the guest's PATH and not by one
// absolute path: the image's usr-merge layout is the tar's, and nfs.sh runs
// the same tools by name (its require_commands audit). Resolved once at
// start: both the differential and the --serverhelper re-exec use them.
struct Tools {
  std::string mount;
  std::string umount;
  std::string python3;
  std::string rpcbind;
  std::string idmapd;
  std::string nfsd;
  std::string mountd;
  std::string exportfs;
};

// The guest's PATH, from this process's environment; the usual directories
// when the guest's shell gave none.
std::string SearchPath() {
  const char *path = std::getenv("PATH");
  if (path != nullptr && path[0] != '\0') {
    return path;
  }
  return "/usr/sbin:/usr/bin:/sbin:/bin";
}

// The first regular file `name` in the directories of `path`.
absl::StatusOr<std::string> Resolve(std::string_view name,
                                    std::string_view path) {
  for (std::string_view dir : absl::StrSplit(path, ':', absl::SkipEmpty())) {
    std::string candidate = absl::StrCat(dir, "/", name);
    absl::StatusOr<struct stat> st = syscalls::stat(candidate);
    if (absl::IsNotFound(st.status())) continue;
    RETURN_IF_ERROR(st.status());
    if (S_ISREG(st->st_mode)) return candidate;
  }
  return NotFoundErrorBuilder()
         << name << ": not found in the guest's PATH (" << path << ")";
}

absl::StatusOr<Tools> ResolveTools() {
  std::string path = SearchPath();
  Tools t;
  ASSIGN_OR_RETURN(t.mount, Resolve("mount", path));
  ASSIGN_OR_RETURN(t.umount, Resolve("umount", path));
  ASSIGN_OR_RETURN(t.python3, Resolve("python3", path));
  ASSIGN_OR_RETURN(t.rpcbind, Resolve("rpcbind", path));
  ASSIGN_OR_RETURN(t.idmapd, Resolve("rpc.idmapd", path));
  ASSIGN_OR_RETURN(t.nfsd, Resolve("rpc.nfsd", path));
  ASSIGN_OR_RETURN(t.mountd, Resolve("rpc.mountd", path));
  ASSIGN_OR_RETURN(t.exportfs, Resolve("exportfs", path));
  Log(absl::StrCat("tools: mount=", t.mount, " python3=", t.python3,
                   " rpc.nfsd=", t.nfsd, " exportfs=", t.exportfs));
  return t;
}

// knfsd's command line, for the start and for the reboot restart.
std::vector<std::string> NfsdCommand(const Tools &tools) {
  std::vector<std::string> command = {tools.nfsd};
  for (std::string_view arg : kNfsdArgs) command.emplace_back(arg);
  return command;
}

// Runs python3 -c `script` with `args` in `directory` and returns what it
// printed; its standard error goes to the serial log. `what` names the
// script in an error.
absl::StatusOr<std::string> RunPython(const Tools &tools, std::string_view what,
                                      std::string_view directory,
                                      std::string_view script,
                                      const std::vector<std::string> &args) {
  std::vector<std::string> argv = {tools.python3, "-c", std::string(script)};
  argv.insert(argv.end(), args.begin(), args.end());
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(tools.python3, argv, Capture::kStdout,
                              {.directory = directory}));
  RETURN_IF_ERROR(ExitedZero(what, run.wait_status));
  return std::move(run.output);
}

// A daemon the runner started, held by its pidfd. The pidfd comes from
// pidfd_open(2) right after fork(2): the child is the runner's and unreaped,
// so its pid names no other process until Stop reaps it. Stop signals it
// through the pidfd and waits for it to poll readable on exit (Linux
// v7.3-rc7, fs/pidfs.c: pidfd_poll).
class Daemon {
 public:
  // Starts argv in the background, its stdout and stderr to `log_path`.
  static absl::StatusOr<Daemon> Start(const std::vector<std::string> &argv,
                                      std::string_view log_path);

  // The pid, for testutil waitmount, which takes nothing else.
  pid_t pid() const { return pid_; }

  // SIGTERM, then the wait for its exit and the reap; logs how it ended.
  absl::Status Stop();

  // Stop for a daemon whose SIGTERM exit is its normal way out: an error if
  // it had already exited before it was signalled, or if it then ended any
  // way but exiting 0.
  absl::Status StopExpectingCleanExit();

 private:
  Daemon(std::string name, pid_t pid, FileDescriptor pidfd)
      : name_(std::move(name)), pid_(pid), pidfd_(std::move(pidfd)) {}

  std::string name_;
  pid_t pid_;
  FileDescriptor pidfd_;

  // SIGTERM, the wait for its exit and the reap; its wait status.
  absl::StatusOr<int> SignalAndReap();
};

absl::StatusOr<Daemon> Daemon::Start(const std::vector<std::string> &argv,
                                     std::string_view log_path) {
  ASSIGN_OR_RETURN(
      FileDescriptor log,
      syscalls::open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0644));
  ASSIGN_OR_RETURN(pid_t pid, syscalls::fork());
  if (pid == 0) {
    if (!syscalls::dup2(log, STDOUT_FILENO).ok() ||
        !syscalls::dup2(log, STDERR_FILENO).ok()) {
      syscalls::_exit(kExitSetupFailed);
    }
    syscalls::execv(argv[0], argv).IgnoreError();
    syscalls::_exit(kExitExecFailed);
  }
  absl::StatusOr<FileDescriptor> pidfd = syscalls::pidfd_open(pid);
  if (!pidfd.ok()) {
    // No pidfd to signal through: the pid is all there is, and the child is
    // still unreaped, so it is this child's.
    absl::Status killed = syscalls::kill(pid, SIGKILL);
    if (!killed.ok()) Log(absl::StrCat("killing ", argv[0], ": ", killed));
    int wait_status = 0;
    LogCleanup(absl::StrCat("reaping ", argv[0]),
               syscalls::waitpid(pid, &wait_status, 0).status());
    return pidfd.status();
  }
  return Daemon(argv[0], pid, *std::move(pidfd));
}

absl::StatusOr<int> Daemon::SignalAndReap() {
  RETURN_IF_ERROR(syscalls::pidfd_send_signal(pidfd_, SIGTERM)) << name_;
  // A negative timeout waits for the event (poll(2)).
  RETURN_IF_ERROR(syscalls::poll(pidfd_, POLLIN, -1).status()) << name_;
  int wait_status = 0;
  RETURN_IF_ERROR(syscalls::waitpid(pid_, &wait_status, 0).status()) << name_;
  Log(absl::StrCat(name_, " ", DescribeWaitStatus(wait_status)));
  return wait_status;
}

absl::Status Daemon::Stop() { return SignalAndReap().status(); }

absl::Status Daemon::StopExpectingCleanExit() {
  // WNOHANG asks whether it has ended, without waiting (waitpid(2)): a
  // result of its pid is the reap of a daemon that died on its own.
  int early_status = 0;
  ASSIGN_OR_RETURN(pid_t ended,
                   syscalls::waitpid(pid_, &early_status, WNOHANG));
  if (ended == pid_) {
    return InternalErrorBuilder()
           << name_ << " had already ended before it was stopped: "
           << DescribeWaitStatus(early_status);
  }
  ASSIGN_OR_RETURN(int wait_status, SignalAndReap());
  return ExitedZero(absl::StrCat(name_, " on SIGTERM"), wait_status);
}

// Whether `mnt` is a mount point in /proc/mounts and, when `device` is
// present, a mount of that device. Each line starts "<device> <mount point> ".
absl::StatusOr<bool> Mounted(std::string_view mnt,
                             std::optional<std::string_view> device) {
  ASSIGN_OR_RETURN(std::string mounts, ReadFileToString("/proc/mounts"));
  for (std::string_view line :
       absl::StrSplit(mounts, '\n', absl::SkipEmpty())) {
    std::pair<std::string_view, std::string_view> fields =
        absl::StrSplit(line, ' ');
    if (fields.second == mnt &&
        (!device.has_value() || fields.first == *device)) {
      return true;
    }
  }
  return false;
}

// The kernel command line's word that starts with `prefix`, without it
// (qemu_test's cmdline=).
absl::StatusOr<std::optional<std::string>> CmdlineWord(
    std::string_view prefix) {
  ASSIGN_OR_RETURN(std::string cmdline, ReadFileToString("/proc/cmdline"));
  for (std::string_view word :
       absl::StrSplit(cmdline, ' ', absl::SkipEmpty())) {
    if (absl::ConsumePrefix(&word, prefix)) return std::string(word);
  }
  return std::nullopt;
}

// The dcfs_pynfs_codes= word, as the comma-separated codes and flags it names
// (commas, not spaces: the kernel command line splits on spaces): the way a
// run of this target asks for a subset without touching the BUILD file. Empty
// when absent.
absl::StatusOr<std::vector<std::string>> CmdlineCodes() {
  ASSIGN_OR_RETURN(std::optional<std::string> codes,
                   CmdlineWord("dcfs_pynfs_codes="));
  if (!codes.has_value()) return std::vector<std::string>();
  return std::vector<std::string>(
      absl::StrSplit(*codes, ',', absl::SkipEmpty()));
}

// A suite, the codes and flags it knows, and those of the request it is
// asked to run.
struct SuiteRequest {
  Suite suite;
  // Its test codes, and the codes and flags together.
  absl::btree_set<std::string> codes;
  absl::btree_set<std::string> known;
  absl::btree_set<std::string> names;
};

// One pynfs run: testserver.py against the current export, its pickle read
// back with the suite's own testmod.
absl::StatusOr<std::vector<PynfsResult>> RunSuite(
    const Tools &tools, const Suite &suite, std::string_view phase,
    const absl::btree_set<std::string> &request) {
  std::string_view id = PynfsSuiteId(suite.suite);
  std::string prefix = absl::StrCat(kWork, "/", phase, "-", id);
  std::string pickle = absl::StrCat(prefix, ".pickle");
  // -u and --verbose: testmod prints each test as it starts only under
  // --verbose, and python buffers stdout unless run with -u, so a run that
  // stops answering and is ended by the guest's limit leaves the code it
  // was in the log.
  std::vector<std::string> argv = {
      tools.python3,
      "-u",
      "testserver.py",
      "127.0.0.1:/",
      "--verbose",
      "--maketree",
      // testserver's own dependency runner: the locking tests depend on
      // st_open.testOpen (CODE: MKFILE, "Any test that uses create_confirm
      // should depend on this test"), which locking_tests.txt does not list.
      "--rundeps",
      "--serverhelper",
      kRunner,
      // pynfs runs the helper as `<kRunner> <this word> reboot`, so a lone
      // "reboot" argument stays the pynfs test flag (pynfs_tests.h).
      absl::StrCat("--serverhelperarg=", kPynfsServerHelperArg),
      absl::StrCat("--xmlout=", prefix, ".xml"),
      absl::StrCat("--outfile=", pickle),
  };
  argv.insert(argv.end(), request.begin(), request.end());
  std::string what =
      absl::StrCat("phase ", phase, ": testserver.py (", id, ")");
  Log(absl::StrCat(what, " ",
                   absl::StrJoin(absl::MakeConstSpan(argv).subspan(1), " ")));
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(tools.python3, argv, Capture::kNothing,
                              {.directory = suite.dir}));
  RETURN_IF_ERROR(ExitedZero(what, run.wait_status))
      << "its output is in the log above";
  ASSIGN_OR_RETURN(std::string out,
                   RunPython(tools, absl::StrCat("reading ", pickle), suite.dir,
                             kReadResults, {std::string(suite.libs), pickle}));
  return ParsePynfsResults(out);
}

// The codes and the flags a suite knows, from its own --showcodes and
// --showflags (they also exercise the generated modules end to end, so a
// generation failure is named here and not halfway through the first run).
struct Vocabulary {
  absl::btree_set<std::string> codes;
  absl::btree_set<std::string> known;
};

absl::StatusOr<Vocabulary> SuiteVocabulary(const Tools &tools,
                                           const Suite &suite) {
  Vocabulary vocabulary;
  for (std::string_view option : {"--showcodes", "--showflags"}) {
    ASSIGN_OR_RETURN(
        std::string out,
        RunPython(tools,
                  absl::StrCat("suite ", PynfsSuiteId(suite.suite),
                               ": testserver.py ", option),
                  suite.dir, kShowVocabulary, {std::string(option)}));
    for (std::string_view line : absl::StrSplit(out, '\n', absl::SkipEmpty())) {
      vocabulary.known.emplace(line);
      if (option == "--showcodes") vocabulary.codes.emplace(line);
    }
  }
  return vocabulary;
}

// The request split by suite: each name goes to every suite that knows it
// (the code spaces overlap), and one neither knows is an error here and not
// a testserver usage error halfway into the plain phase.
absl::StatusOr<std::vector<SuiteRequest>> SplitRequest(
    const Tools &tools, const std::vector<std::string> &requested) {
  std::vector<SuiteRequest> requests;
  for (const Suite &suite : kSuites) {
    ASSIGN_OR_RETURN(Vocabulary vocabulary, SuiteVocabulary(tools, suite));
    requests.push_back(
        {suite, std::move(vocabulary.codes), std::move(vocabulary.known), {}});
  }
  for (const std::string &name : requested) {
    bool anyone = false;
    for (SuiteRequest &request : requests) {
      if (!request.known.contains(name)) continue;
      request.names.insert(name);
      anyone = true;
    }
    if (!anyone) {
      return InvalidArgumentErrorBuilder()
             << "no suite knows the code or flag '" << name << "'";
    }
  }
  for (const SuiteRequest &request : requests) {
    Log(absl::StrCat("requested (", PynfsSuiteId(request.suite.suite),
                     "): ", absl::StrJoin(request.names, " ")));
  }
  return requests;
}

// --- the backing, the daemon and knfsd -------------------------------------

// Mounts the backing at kSrc and checks that kSrc is a mount of it:
// uml_runner made the backing (mke2fs on the image), and a mount of any
// other device would serve the wrong filesystem.
absl::Status MountBacking(const Tools &tools) {
  RETURN_IF_ERROR(syscalls::mkdir(kSrc, 0755));
  Log(absl::StrCat("mounting the backing (", kBackingDev, ", ext4) at ", kSrc));
  RETURN_IF_ERROR(RunCommand({tools.mount, kBackingDev, kSrc}));
  absl::Cleanup unmount = [&tools] {
    LogCleanup("unmounting the backing", RunCommand({tools.umount, kSrc}));
  };
  ASSIGN_OR_RETURN(bool mounted, Mounted(kSrc, kBackingDev));
  if (!mounted) {
    return FailedPreconditionErrorBuilder()
           << kSrc << " is not a mount of " << kBackingDev;
  }
  std::move(unmount).Cancel();
  return absl::OkStatus();
}

// How StopDcfs stops dcfs: kJudged for the end of a run that got as far as
// stopping it, where its exit is part of the verdict, and kLenient on an
// error path, which has a failure to report already.
enum class DcfsStop { kLenient, kJudged };

absl::Status StopDcfs(const Tools &tools, Daemon &dcfs, DcfsStop how) {
  absl::Status stopped =
      how == DcfsStop::kJudged ? dcfs.StopExpectingCleanExit() : dcfs.Stop();
  // lib.sh's stop_daemon: SIGTERM may leave a mount needing forced unmount.
  absl::StatusOr<bool> mounted = Mounted(kMnt, std::nullopt);
  absl::Status unmounted;
  if (!mounted.ok() || *mounted) {
    unmounted = RunCommand({tools.umount, "-f", kMnt});
  }
  RETURN_IF_ERROR(stopped);
  RETURN_IF_ERROR(mounted.status());
  return unmounted;
}

// An error if dcfs logged at the error severity; the run's error is printed
// with the daemons' logs (RunnerMain). Read once dcfs has stopped, when its
// log is complete.
absl::Status CheckDcfsLog() {
  ASSIGN_OR_RETURN(std::string log,
                   ReadFileToString(absl::StrCat(kWork, "/dcfs.log")));
  std::vector<std::string> errors = ErrorLines(log);
  if (errors.empty()) return absl::OkStatus();
  return InternalErrorBuilder()
         << "dcfs logged " << errors.size()
         << " error line(s), the first: " << errors.front();
}

// The command that serves kSrc at kMnt in the foreground: mount.dcfs, unless
// the dcfs_pynfs_daemon= word names the program of another file system in the
// image, which takes the two paths.
absl::StatusOr<std::vector<std::string>> DaemonCommand() {
  ASSIGN_OR_RETURN(std::optional<std::string> program,
                   CmdlineWord("dcfs_pynfs_daemon="));
  if (program.has_value()) {
    return std::vector<std::string>{*std::move(program), kSrc, kMnt};
  }
  return std::vector<std::string>{
      kMountDcfs, "-o",
      absl::StrCat("dcfs.cache_db=", kCacheDb, ",dcfs.foreground"), kSrc, kMnt};
}

// Starts the file system under test and waits for its mount. testutil waitmount
// blocks until the mount appears or the daemon exits: the event wait lib.sh's
// start_daemon uses, not a poll of our own.
absl::StatusOr<Daemon> StartDcfs(const Tools &tools) {
  RETURN_IF_ERROR(syscalls::mkdir(kCacheDir, 0755));
  RETURN_IF_ERROR(syscalls::mkdir(kMnt, 0755));
  ASSIGN_OR_RETURN(std::vector<std::string> command, DaemonCommand());
  Log(absl::StrCat("starting ", absl::StrJoin(command, " ")));
  ASSIGN_OR_RETURN(Daemon dcfs,
                   Daemon::Start(command, absl::StrCat(kWork, "/dcfs.log")));
  absl::Cleanup stop = [&tools, &dcfs] {
    LogCleanup("stopping dcfs", StopDcfs(tools, dcfs, DcfsStop::kLenient));
  };
  RETURN_IF_ERROR(RunCommand(
      {kTestutil, "waitmount", kMnt, "present", absl::StrCat(dcfs.pid())}))
      << "dcfs did not mount " << kMnt;
  std::move(stop).Cancel();
  return dcfs;
}

// The NFS server's daemons, as guest/nfs.sh starts them.
struct NfsServer {
  Daemon rpcbind;
  Daemon idmapd;
  Daemon mountd;
};

absl::StatusOr<NfsServer> StartKnfsd(const Tools &tools) {
  RETURN_IF_ERROR(RunCommand({tools.mount, "-t", "nfsd", "nfsd", kNfsdFs}));
  absl::Cleanup unmount_nfsd = [&tools] {
    LogCleanup("unmounting nfsd", RunCommand({tools.umount, kNfsdFs}));
  };
  RETURN_IF_ERROR(syscalls::mkdir(kRpcPipefs, 0755));
  RETURN_IF_ERROR(
      RunCommand({tools.mount, "-t", "rpc_pipefs", "sunrpc", kRpcPipefs}));
  absl::Cleanup unmount_rpc = [&tools] {
    LogCleanup("unmounting rpc_pipefs", RunCommand({tools.umount, kRpcPipefs}));
  };
  ASSIGN_OR_RETURN(Daemon rpcbind,
                   Daemon::Start({tools.rpcbind, "-f"},
                                 absl::StrCat(kWork, "/rpcbind.log")));
  absl::Cleanup stop_rpcbind = [&rpcbind] {
    LogCleanup("stopping rpcbind", rpcbind.Stop());
  };
  ASSIGN_OR_RETURN(
      Daemon idmapd,
      Daemon::Start({tools.idmapd, "-f"}, absl::StrCat(kWork, "/idmapd.log")));
  absl::Cleanup stop_idmapd = [&idmapd] {
    LogCleanup("stopping idmapd", idmapd.Stop());
  };
  Log("starting knfsd (rpc.nfsd)");
  // nfs-utils 2.6.2-4+deb12u1, utils/nfsd/nfssvc.c:nfssvc_threads,
  // reports a failed thread-count write; utils/nfsd/nfsd.c:main does not
  // undo it. Linux v6.18.65, net/sunrpc/svc.c:svc_start_kthreads can fail
  // after earlier threads started. Arm cleanup before the call; the full
  // source chain is in docs/plan/notes/F1131/nfsd-startup.md.
  absl::Cleanup stop_threads = [&tools] {
    LogCleanup("stopping knfsd", RunCommand({tools.nfsd, "0"}));
  };
  RETURN_IF_ERROR(RunCommand(NfsdCommand(tools)));
  ASSIGN_OR_RETURN(Daemon mountd,
                   Daemon::Start({tools.mountd, "--no-nfs-version", "3",
                                  "--nfs-version", "4", "--foreground"},
                                 absl::StrCat(kWork, "/mountd.log")));
  std::move(stop_threads).Cancel();
  std::move(stop_idmapd).Cancel();
  std::move(stop_rpcbind).Cancel();
  std::move(unmount_rpc).Cancel();
  std::move(unmount_nfsd).Cancel();
  return NfsServer{std::move(rpcbind), std::move(idmapd), std::move(mountd)};
}

absl::Status GenerateXdr(const Tools &tools) {
  Log("generating the suite's XDR modules (xdrgen over every .x)");
  ASSIGN_OR_RETURN(std::string out, RunPython(tools, "XDR generation",
                                              kSuiteRoot, kGenerate, {}));
  Log(out);
  return absl::OkStatus();
}

// --- the two exports --------------------------------------------------------

absl::Status Export(const Tools &tools, std::string_view path) {
  Log(absl::StrCat("exporting ", path));
  RETURN_IF_ERROR(RunCommand(
      {tools.exportfs, "-o", kExportOpts, absl::StrCat("127.0.0.1:", path)}));
  absl::Cleanup unexport = [&tools, path] {
    LogCleanup(
        "removing export",
        RunCommand({tools.exportfs, "-u", absl::StrCat("127.0.0.1:", path)}));
  };
  // nfs.sh's flush after touching an export: makes nfsd re-resolve the
  // export path fresh instead of at its own leisure.
  RETURN_IF_ERROR(RunCommand({tools.exportfs, "-f"}));
  std::move(unexport).Cancel();
  return absl::OkStatus();
}

absl::Status Unexport(const Tools &tools, std::string_view path) {
  return RunCommand({tools.exportfs, "-u", absl::StrCat("127.0.0.1:", path)});
}

// nfs.sh's grace wait, as an event: a loopback mount, a create and a remove
// through the kernel client, which retries NFS4ERR_GRACE as pynfs's does not.
// The remove is the wait: nfsd4_remove returns nfserr_grace while
// opens_in_grace (fs/nfsd/nfs4proc.c, Linux v6.18); the mount and
// nfsd4_create have no grace check. It is the last step and every step's
// failure is an error, so a return means grace has ended. The mount names the
// pseudo-root "127.0.0.1:/" (the fsid=0 export); README.md has the rest.
absl::Status WaitOutGraceThroughProbe(const Tools &tools) {
  Log("waiting out the grace period (probe mount)");
  RETURN_IF_ERROR(RunCommand({tools.mount, "-t", "nfs4", "-o",
                              "vers=4.0,nolock", "127.0.0.1:/", kProbe}))
      << "the probe mount; nfsd's export or the grace wait failed";
  absl::Cleanup unmount = [&tools] {
    absl::Status unmounted = RunCommand({tools.umount, kProbe});
    if (!unmounted.ok()) Log(absl::StrCat("unmounting the probe: ", unmounted));
  };
  RETURN_IF_ERROR(syscalls::mkdir(kProbeDir, 0755))
      << "the probe create; the server refused it";
  RETURN_IF_ERROR(syscalls::rmdir(kProbeDir))
      << "the probe remove; the server may still be in grace";
  std::move(unmount).Cancel();
  return RunCommand({tools.umount, kProbe});
}

// The start of the run's wait: the probe's mount point is made once, and the
// pynfs helper's own waits (below) reuse it.
absl::Status WaitOutGrace(const Tools &tools) {
  RETURN_IF_ERROR(syscalls::mkdir(kProbe, 0755));
  return WaitOutGraceThroughProbe(tools);
}

// What one export gave: the outcomes of the suites that produced results,
// and whether every suite did (a suite that did not is in the log).
struct PhaseResult {
  OutcomeMap outcomes;
  bool complete = true;
};

PhaseResult RunSuites(const Tools &tools, std::string_view phase,
                      const std::vector<SuiteRequest> &requests) {
  PhaseResult result;
  for (const SuiteRequest &request : requests) {
    // Nothing of the request is this suite's: testserver.py would exit 2
    // ("No tests given") and the phase would read as incomplete.
    if (request.names.empty()) continue;
    absl::StatusOr<std::vector<PynfsResult>> ran =
        RunSuite(tools, request.suite, phase, request.names);
    if (!ran.ok()) {
      Log(absl::StrCat("phase ", phase, ": ", ran.status()));
      result.complete = false;
      continue;
    }
    for (PynfsResult &r : *ran) {
      result.outcomes[{request.suite.suite, std::move(r.code)}] =
          std::move(r.outcome);
    }
  }
  return result;
}

struct Differential {
  PhaseResult plain;
  PhaseResult dcfs;
};

// Phase A: the plain backing exported and run. It writes the backing
// directly (pynfs --maketree and every test's files), which dcfs, assuming
// it is the only writer (docs/design.md, Assumptions: exclusive access),
// must not be mounted on: RunDifferentialTest starts dcfs only after this
// has returned, the export gone.
absl::StatusOr<PhaseResult> RunPlainPhase(
    const Tools &tools, const std::vector<SuiteRequest> &requests) {
  RETURN_IF_ERROR(Export(tools, kSrc));
  absl::Cleanup unexport = [&tools] {
    LogCleanup("removing plain export", Unexport(tools, kSrc));
  };
  RETURN_IF_ERROR(WaitOutGrace(tools));
  PhaseResult plain = RunSuites(tools, "plain", requests);
  std::move(unexport).Cancel();
  RETURN_IF_ERROR(Unexport(tools, kSrc));
  return plain;
}

// Phase B: the dcfs mount exported and run, with the same options and the
// same nfsd. The backing is what phase A left (its /tmp emptied by pynfs's
// own cleanup, its /tree). That is a starting state of pynfs's own
// making for each run: --maketree recreates /tree's objects
// (nfs4.0/servertests/environment.py, _maketree; nfs4.1's likewise) and the
// init empties the test directory, so no test sees what the other phase
// created.
absl::StatusOr<PhaseResult> RunDcfsPhase(
    const Tools &tools, const std::vector<SuiteRequest> &requests) {
  RETURN_IF_ERROR(Export(tools, kMnt));
  absl::Cleanup unexport = [&tools] {
    LogCleanup("removing dcfs export", Unexport(tools, kMnt));
  };
  PhaseResult dcfs = RunSuites(tools, "dcfs", requests);
  std::move(unexport).Cancel();
  RETURN_IF_ERROR(Unexport(tools, kMnt));
  return dcfs;
}

// --- the comparison ---------------------------------------------------------

// Whether a phase touched the code. testmod marks a test the run filter did
// not ask for OMIT with the message "Failed runfilter" (never touched), and
// one whose dependency failed OMIT with the dependency's status (a SKIP: it
// IS compared -- a dependency failing on one export only is exactly the
// divergence the differential looks for).
bool Touched(const PynfsOutcome &o) {
  return !(o.outcome == PynfsClass::kOmit && o.msg == "Failed runfilter");
}

// The counts of the summary line.
struct Tally {
  int compared = 0;
  int passes = 0;
  int skips = 0;
  int expected = 0;
  int uncovered = 0;
  absl::btree_set<std::string> uncovered_rows;
  int failures = 0;
  // The baseline entries some code matched.
  absl::btree_set<const PynfsBaselineEntry *> matched;
};

// One code's verdict, counted in `tally` and printed as the guest TEST and
// TIME lines lib.sh's pass/fail print (uml_runner's verdict comes from
// guest/init's final line; these are the per-check lines every other guest
// script leaves in the serial log). The outcome classes are testmod's: PASS,
// WARNING, UNSUPPORTED, FAILURE and OMIT.
void Judge(const std::vector<PynfsBaselineEntry> &baseline, PynfsSuite suite,
           const std::string &code, const PynfsOutcome &p,
           const PynfsOutcome &d, Tally &tally) {
  std::string verdict;
  std::string detail;
  bool same = p.outcome == d.outcome;
  if (same &&
      (p.outcome == PynfsClass::kPass || p.outcome == PynfsClass::kWarning)) {
    verdict = "PASS";
    tally.passes++;
  } else if (same && p.outcome == PynfsClass::kOmit) {
    verdict = "SKIP";
    detail = p.msg;
    tally.skips++;
  } else {
    // FAILURE or UNSUPPORTED identically on both exports, or a divergence:
    // accepted only when baseline.txt says so, for the message each failing
    // side gave.
    const PynfsBaselineEntry *absl_nullable e =
        FindPynfsBaseline(baseline, suite, code, p, d);
    if (e != nullptr) tally.matched.insert(e);
    if (e == nullptr) {
      verdict = "FAIL";
      detail =
          same ? p.msg
               : absl::StrCat("divergence: plain=", PynfsClassName(p.outcome),
                              " dcfs=", PynfsClassName(d.outcome),
                              "; plain: ", p.msg, "; dcfs: ", d.msg);
      tally.failures++;
    } else if (e->uncovered_row.has_value()) {
      // The code ran on nothing: counted apart from the expected failures,
      // so the summary does not read as coverage.
      verdict = "UNCOVERED";
      detail = e->why;
      tally.uncovered++;
      tally.uncovered_rows.insert(*e->uncovered_row);
    } else {
      verdict = same ? "EXPECTED-FAIL" : "EXPECTED-DIVERGENCE";
      detail = e->why;
      tally.expected++;
    }
  }
  std::string_view id = PynfsSuiteId(suite);
  absl::PrintF("TEST %s-%s %s%s\n", id, code, verdict,
               detail.empty() ? "" : absl::StrCat(" (", detail, ")"));
  absl::PrintF("TIME %s-%s plain=%dms dcfs=%dms\n", id, code,
               absl::ToInt64Milliseconds(p.time),
               absl::ToInt64Milliseconds(d.time));
  // The same numbers as a TT-LOG line: a guest on a virtual clock booted twice
  // (uml_boots = 2) fails unless both boots print the same ones.
  absl::PrintF("TT-LOG pynfs %s-%s plain=%dms dcfs=%dms\n", id, code,
               absl::ToInt64Milliseconds(p.time),
               absl::ToInt64Milliseconds(d.time));
}

// Compares every code either phase touched and prints the summary line.
Tally Compare(const std::vector<PynfsBaselineEntry> &baseline,
              const std::vector<SuiteRequest> &requests, bool full_run,
              const Differential &diff) {
  absl::btree_set<std::pair<PynfsSuite, std::string>> touched;
  auto collect = [&touched](const OutcomeMap &outcomes) {
    for (const auto &[key, outcome] : outcomes) {
      if (Touched(outcome)) touched.insert(key);
    }
  };
  collect(diff.plain.outcomes);
  collect(diff.dcfs.outcomes);
  Tally tally;
  for (const auto &[suite, code] : touched) {
    tally.compared++;
    auto p = diff.plain.outcomes.find({suite, code});
    auto d = diff.dcfs.outcomes.find({suite, code});
    if (p == diff.plain.outcomes.end() || d == diff.dcfs.outcomes.end()) {
      // The suite failed on the other export (that phase is incomplete).
      absl::PrintF("TEST %s-%s FAIL (no result on the %s export)\n",
                   PynfsSuiteId(suite), code,
                   p == diff.plain.outcomes.end() ? "plain" : "dcfs");
      tally.failures++;
      continue;
    }
    Judge(baseline, suite, code, p->second, d->second, tally);
  }
  // A code asked for that no export ran is no evidence either way: testmod
  // marks a test its run filter did not select "Failed runfilter", so the
  // loop above never saw it.
  for (const SuiteRequest &request : requests) {
    for (const std::string &name : request.names) {
      if (!request.codes.contains(name) ||
          touched.contains({request.suite.suite, name})) {
        continue;
      }
      absl::PrintF("TEST %s-%s FAIL (requested, but neither export ran it)\n",
                   PynfsSuiteId(request.suite.suite), name);
      tally.failures++;
    }
  }
  // An entry no code matched records a failure that is gone: left in, it
  // would accept the next one. A run restricted to some codes can only
  // judge the entries of the codes it asked for.
  for (const PynfsBaselineEntry &entry : baseline) {
    if (tally.matched.contains(&entry)) continue;
    if (!full_run) {
      bool requested = false;
      for (const SuiteRequest &request : requests) {
        requested = requested || (request.suite.suite == entry.suite &&
                                  request.names.contains(entry.code));
      }
      if (!requested) continue;
    }
    absl::PrintF(
        "BASELINE %s-%s STALE (matched no code: remove it from baseline.txt)\n",
        PynfsSuiteId(entry.suite), entry.code);
    tally.failures++;
  }
  if (tally.compared == 0) {
    absl::PrintF("pynfs_runner: no code was compared\n");
    tally.failures++;
  }
  absl::PrintF(
      "pynfs_runner: %d codes compared: %d PASS or WARNING, %d SKIP, %d "
      "expected (baseline.txt), %d ran on nothing%s, %d FAIL\n",
      tally.compared, tally.passes, tally.skips, tally.expected,
      tally.uncovered,
      tally.uncovered == 0
          ? ""
          : absl::StrCat(" (uncovered until ",
                         absl::StrJoin(tally.uncovered_rows, ", "), ")"),
      tally.failures);
  return tally;
}

// --- teardown ---------------------------------------------------------------

// Attempt every release even when an earlier one fails.
absl::Status StopKnfsd(const Tools &tools, NfsServer &server) {
  absl::Status unexported = RunCommand({tools.exportfs, "-ua"});
  absl::Status stopped_threads = RunCommand({tools.nfsd, "0"});
  absl::Status stopped_mountd = server.mountd.Stop();
  absl::Status stopped_idmapd = server.idmapd.Stop();
  absl::Status stopped_rpcbind = server.rpcbind.Stop();
  absl::Status unmounted_rpc = RunCommand({tools.umount, kRpcPipefs});
  absl::Status unmounted_nfsd = RunCommand({tools.umount, kNfsdFs});
  RETURN_IF_ERROR(unexported);
  RETURN_IF_ERROR(stopped_threads);
  RETURN_IF_ERROR(stopped_mountd);
  RETURN_IF_ERROR(stopped_idmapd);
  RETURN_IF_ERROR(stopped_rpcbind);
  RETURN_IF_ERROR(unmounted_rpc);
  return unmounted_nfsd;
}

// The whole run: whether every code compared as accepted and both phases
// produced every suite's results. An error is a setup failure.
absl::StatusOr<bool> RunDifferentialTest(const Tools &tools,
                                         const std::vector<std::string> &args) {
  ASSIGN_OR_RETURN(std::vector<PynfsBaselineEntry> baseline,
                   ReadPynfsBaseline(kBaseline));
  // The requested set: the guest script's arguments, else the kernel
  // command line's dcfs_pynfs_codes=, else the checked-in list.
  ASSIGN_OR_RETURN(std::vector<std::string> cmdline, CmdlineCodes());
  ASSIGN_OR_RETURN(std::vector<std::string> requested,
                   SelectPynfsRequest(args, cmdline, kTests));
  // Only a run of the checked-in list judges every baseline entry.
  bool full_run = args.empty() && cmdline.empty();
  RETURN_IF_ERROR(syscalls::mkdir(kWork, 0755));

  RETURN_IF_ERROR(MountBacking(tools));
  absl::Cleanup unmount_backing = [&tools] {
    LogCleanup("unmounting the backing", RunCommand({tools.umount, kSrc}));
  };
  ASSIGN_OR_RETURN(NfsServer server, StartKnfsd(tools));
  absl::Cleanup stop_knfsd = [&tools, &server] {
    LogCleanup("stopping knfsd", StopKnfsd(tools, server));
  };
  RETURN_IF_ERROR(GenerateXdr(tools));
  ASSIGN_OR_RETURN(std::vector<SuiteRequest> requests,
                   SplitRequest(tools, requested));

  ASSIGN_OR_RETURN(PhaseResult plain, RunPlainPhase(tools, requests));
  ASSIGN_OR_RETURN(Daemon dcfs, StartDcfs(tools));
  absl::Cleanup stop_dcfs = [&tools, &dcfs] {
    LogCleanup("stopping dcfs", StopDcfs(tools, dcfs, DcfsStop::kLenient));
  };
  ASSIGN_OR_RETURN(PhaseResult dcfs_phase, RunDcfsPhase(tools, requests));
  Differential diff{std::move(plain), std::move(dcfs_phase)};
  Tally tally = Compare(baseline, requests, full_run, diff);

  std::move(stop_knfsd).Cancel();
  std::move(stop_dcfs).Cancel();
  std::move(unmount_backing).Cancel();
  absl::Status stopped_knfsd = StopKnfsd(tools, server);
  absl::Status stopped_dcfs = StopDcfs(tools, dcfs, DcfsStop::kJudged);
  absl::Status dcfs_log = CheckDcfsLog();
  absl::Status unmounted_backing = RunCommand({tools.umount, kSrc});
  RETURN_IF_ERROR(stopped_knfsd);
  RETURN_IF_ERROR(stopped_dcfs);
  RETURN_IF_ERROR(dcfs_log);
  RETURN_IF_ERROR(unmounted_backing);
  return tally.failures == 0 && diff.plain.complete && diff.dcfs.complete;
}

// pynfs's --serverhelper mode: the st_reboot.py files exec the helper with a
// request after --serverhelperarg's word, synchronously, while this runner
// waits on testserver.py. "reboot" bounces knfsd the way guest/nfs.sh's
// nfs-db-wipe check does (rpc.nfsd 0, then the restart); the fresh grace
// period is what the reboot tests run in. "wait-grace-end" (the pynfs patch)
// returns once the server is out of grace: pynfs's own sleep of lease + 5 s
// fell short of the 90 s grace, which ends when the server's timer runs
// (README.md).
absl::Status BounceKnfsd(const Tools &tools) {
  Log("serverhelper: rebooting the server (bouncing knfsd)");
  RETURN_IF_ERROR(RunCommand({tools.nfsd, "0"}));
  RETURN_IF_ERROR(RunCommand(NfsdCommand(tools)));
  Log("serverhelper: knfsd is back up");
  return absl::OkStatus();
}

// The helper's bounce when pynfs asks for it, else the differential.
absl::StatusOr<bool> Run(const std::vector<std::string> &args) {
  ASSIGN_OR_RETURN(Tools tools, ResolveTools());
  if (IsPynfsServerHelperReboot(args)) {
    RETURN_IF_ERROR(BounceKnfsd(tools));
    return true;
  }
  if (IsPynfsServerHelperWaitGraceEnd(args)) {
    RETURN_IF_ERROR(WaitOutGraceThroughProbe(tools));
    return true;
  }
  return RunDifferentialTest(tools, args);
}

// The runner's exit code: 0 when the run passed, 1 otherwise. An error is
// printed with the daemons' logs.
int RunnerMain(const std::vector<std::string> &args) {
  absl::StatusOr<bool> passed = Run(args);
  if (passed.ok()) return *passed ? 0 : 1;
  absl::FPrintF(stderr, "pynfs_runner: %v\n", passed.status());
  fflush(stderr);
  DumpDaemonLogs();
  return 1;
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  std::span<char *> args = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::span<char *> rest = args.subspan(1);
  return dcfs::RunnerMain(std::vector<std::string>(rest.begin(), rest.end()));
}
