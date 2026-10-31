// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_launch.h"

#include <fcntl.h>
#include <sys/types.h>

#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "google/protobuf/json/json.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_claim.h"
#include "tools/agents/foreman_io.h"
#include "tools/agents/foreman_journal.h"
#include "tools/agents/foreman_owner.h"
#include "tools/agents/foreman_preflight.h"
#include "tools/test_first.h"

namespace dcfs::foreman {
namespace {

// The model's number for the launch that is refused: run 1 is the holder
// (formal/ForemanTrace.tla replays two runs on one lane).
constexpr int kRefusedRun = 2;

// The modes of the files and directories of a run: rw-r--r-- and rwxr-xr-x
// (chosen: the usual ones under umask 022).
constexpr mode_t kFileMode = 0644;
constexpr mode_t kDirMode = 0755;

// Refuse: the lane is held. The holder's journal says so (run 2), and nothing
// else is written.
absl::Status Refused(std::string_view lane) {
  ASSIGN_OR_RETURN(Holder holder, Claim::ReadHolder(lane));
  if (holder.run_dir().empty()) {
    return absl::UnavailableError(
        absl::StrCat("the lane ", lane,
                     " is held by a launch that has not recorded its run"));
  }
  absl::Status recorded = absl::OkStatus();
  absl::StatusOr<Journal> journal =
      Journal::OpenFile(absl::StrCat(holder.run_dir(), "/", kJournalFile),
                        Journal::Open::kExisting);
  if (journal.ok()) {
    recorded = journal->Record({.action = "refuse", .run = kRefusedRun});
  } else {
    recorded = journal.status();
  }
  return absl::UnavailableError(absl::StrCat(
      "the lane ", lane, " is held by the run ", holder.run_id(), " (",
      holder.run_dir(), ")",
      recorded.ok() ? ""
                    : absl::StrCat("; the refusal is not recorded: ",
                                   recorded.ToString())));
}

absl::Status WriteNewFile(std::string_view path, std::string_view text) {
  // O_EXCL: a run directory's file is written once.
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      syscalls::open(path, O_WRONLY | O_CREAT | O_EXCL, kFileMode));
  RETURN_IF_ERROR(WriteAll(fd, text));
  return backing::Fsync(fd);
}

// owner.pid: the pid and its start time, so that a wait does not follow a
// recycled pid. The file appears whole (rename), so a wait that finds it never
// reads a torn one; a wait that began before it follows the run directory.
absl::Status PublishOwnerPid(const LaunchOptions &options,
                             std::string_view run_dir, pid_t owner) {
  ASSIGN_OR_RETURN(std::string start_ticks, options.start_ticks(owner));
  std::string pid_path = absl::StrCat(run_dir, "/", kOwnerPidFile);
  std::string pid_tmp = absl::StrCat(pid_path, ".tmp");
  RETURN_IF_ERROR(
      WriteNewFile(pid_tmp, absl::StrCat(owner, " ", start_ticks, "\n")));
  RETURN_IF_ERROR(syscalls::rename(pid_tmp, pid_path));
  return FsyncDirectory(run_dir);
}

}  // namespace

std::string FNumberOf(std::string_view step) {
  (void)step;
  return "";
}

absl::StatusOr<LaunchResult> Launch(test_first::CommandRunner &git,
                                    const LaunchOptions &options) {
  // Admit: the claim first, because everything after it reads or writes the
  // lane. A holder is the refusal.
  absl::StatusOr<Claim> claim = Claim::Acquire(options.lane);
  if (absl::IsUnavailable(claim.status())) return Refused(options.lane);
  RETURN_IF_ERROR(claim.status());

  ASSIGN_OR_RETURN(PreflightPlan plan, Decide(git, options.lane, options.branch,
                                              options.base, options.existing));
  // Everything below writes.
  RETURN_IF_ERROR(Apply(git, options.lane, plan));

  LaunchResult result;
  result.run_id =
      absl::StrCat(options.step, "-", absl::ToUnixSeconds(absl::Now()), "-",
                   syscalls::getpid());
  result.run_dir = absl::StrCat(options.runs_dir, "/", result.run_id);
  RETURN_IF_ERROR(MkdirDurable(result.run_dir, kDirMode));
  RETURN_IF_ERROR(
      MkdirDurable(absl::StrCat(result.run_dir, "/", kControlDir), kDirMode));

  LaunchSpec spec;
  spec.set_run_id(result.run_id);
  spec.set_lane(options.lane);
  spec.set_branch(options.branch);
  spec.set_step(options.step);
  spec.set_base(options.base);
  spec.set_launcher_address(options.launcher_address);
  spec.set_worker_command(options.worker_command);
  spec.set_reviewer_command(options.reviewer_command);
  spec.set_backend(options.backend);
  spec.set_backend_binary(options.backend_binary);
  spec.set_model(options.model);
  spec.set_reviewer_model(options.reviewer_model);
  spec.set_worker_prompt(options.worker_prompt);
  spec.set_reviewer_prompt(options.reviewer_prompt);
  std::string json;
  RETURN_IF_ERROR(google::protobuf::json::MessageToJsonString(spec, &json));
  RETURN_IF_ERROR(
      WriteNewFile(absl::StrCat(result.run_dir, "/", kLaunchFile), json));
  // The journal exists before the holder is published, so a launch that is
  // refused from now on finds it.
  RETURN_IF_ERROR(
      Journal::OpenFile(absl::StrCat(result.run_dir, "/", kJournalFile),
                        Journal::Open::kCreate)
          .status());
  Holder holder;
  holder.set_run_id(result.run_id);
  holder.set_run_dir(result.run_dir);
  RETURN_IF_ERROR(claim->Publish(holder));

  // The owner is this process forked: it inherits the claim's descriptor, so
  // the lane stays claimed after the launcher returns.
  ASSIGN_OR_RETURN(pid_t owner, syscalls::fork());
  if (owner == 0) {
    syscalls::_exit(RunOwnerProcess(spec, result.run_dir, *std::move(claim)));
  }
  // A failure from here on leaves an owner no pid file names, which a wait
  // could not follow: the owner is stopped and reaped before the error is
  // returned.
  absl::Status published = PublishOwnerPid(options, result.run_dir, owner);
  if (!published.ok()) {
    RequestStop(result.run_dir).IgnoreError();
    int status = 0;
    syscalls::waitpid(owner, &status, 0).IgnoreError();
    return published;
  }
  return result;
}

absl::Status RequestStop(std::string_view run_dir) {
  // Creating the file is the request; the owner watches the directory. A
  // second request finds the file there.
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      syscalls::open(absl::StrCat(run_dir, "/", kControlDir, "/", kStopFile),
                     O_WRONLY | O_CREAT, kFileMode));
  return fd.Close();
}

}  // namespace dcfs::foreman
