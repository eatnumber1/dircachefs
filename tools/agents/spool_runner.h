// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_AGENTS_SPOOL_RUNNER_H_
#define DCFS_TOOLS_AGENTS_SPOOL_RUNNER_H_

#include <string>
#include <string_view>
#include <utility>

#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/fd.h"
#include "tools/agents/spool.pb.h"
#include "tools/agents/spool_protocol.h"

namespace dcfs::spool {

// The outcome of a merge_lane invocation (section 8a).
struct Outcome {
  bool ok = false;
  std::string tail;
  std::string commit;
};

// The commands the merge runner runs against the repositories (section 8a,
// "The runner's checkout" and "Publish into main"): the tests fake it.
class Operations : public RepoView {
 public:
  Operations() = default;
  Operations(const Operations &) = delete;
  Operations &operator=(const Operations &) = delete;
  Operations(Operations &&) = delete;
  Operations &operator=(Operations &&) = delete;
  ~Operations() override = default;

  // Whether the lane tip descends from main's tip (read-only fast-forward
  // check).
  virtual absl::StatusOr<bool> IsFastForward(const SpoolRequest &request) = 0;

  // merge_lane --check in the runner's checkout, reset to main's tip first.
  // An error when the reset fails: that does not clear on a retry (a lock
  // left by a git killed in the checkout), so the runner stops (fail-stop).
  virtual absl::StatusOr<Outcome> MergeLaneCheck(
      const SpoolRequest &request) = 0;

  // merge_lane in the runner's checkout (fetch, gates, fast-forward there;
  // writes nothing in main). Returns the passed commit SHA in Outcome::commit.
  virtual Outcome MergeLaneMerge(const SpoolRequest &request) = 0;

  // Fetch the checked commits from the runner's checkout into main (objects
  // only).
  virtual absl::Status PublishObjects(const SpoolRequest &request,
                                      std::string_view commit) = 0;

  // Fast-forward main's ref and tree to commit.
  virtual absl::Status FastForwardMain(const SpoolRequest &request,
                                       std::string_view commit) = 0;

  // Fetch the lane's branch into main (objects). Returns the fetched commit
  // SHA.
  virtual absl::StatusOr<std::string> KeepFetch(
      const SpoolRequest &request) = 0;

  // Create refs/heads/keep-NAME in main (create-only) pointing to commit.
  virtual absl::Status KeepRef(const SpoolRequest &request,
                               std::string_view commit) = 0;

  // Restart recovery checks. Each is an error when it cannot tell (git could
  // not start, was killed, or failed other than by saying no): a restart then
  // fails instead of guessing (plan note, R9).
  // Whether the checked commits are in main already.
  virtual absl::StatusOr<bool> MainHasObjects(const SpoolRequest &request,
                                              std::string_view commit) = 0;

  // Whether the fast-forward of main has happened to commit.
  virtual absl::StatusOr<bool> MainAtCommit(const SpoolRequest &request,
                                            std::string_view commit) = 0;

  // Whether main already has the keep ref at commit.
  virtual absl::StatusOr<bool> MainHasKeepRef(const SpoolRequest &request,
                                              std::string_view commit) = 0;
};

// Configuration options for the merge runner.
struct RunnerOptions {
  // If non-empty, RunOne stops immediately after durably recording this stage,
  // returning an error to simulate a crash before the next step.
  std::string stop_after_stage;
};

// Moves `source_path` aside to `work_dir/bad-<name>` (or a unique holder
// directory if that name is taken). If `source_path` does not exist (ENOENT),
// returns OK.
absl::Status MoveAsideToBad(std::string_view source_path, std::string_view name,
                            std::string_view work_dir);

// Takes the spool's lock, spool.lock in `spool_dir`, with flock(2) LOCK_EX |
// LOCK_NB: one runner per spool (section 8a), held while the returned
// descriptor is open and released by the kernel when its holder dies.
// FailedPrecondition when another runner holds it.
absl::StatusOr<FileDescriptor> LockSpool(std::string_view spool_dir);

// The core state machine of the merge runner over the spool directory
// (plan note docs/plan/notes/lane-containment-deploy-2026-10-31.md, sections 5,
// 6, 8a).
class Runner {
 public:
  Runner(std::string_view spool_dir, Operations &operations,
         RunnerOptions options = {});
  Runner(const Runner &) = delete;
  Runner &operator=(const Runner &) = delete;
  Runner(Runner &&) = delete;
  Runner &operator=(Runner &&) = delete;
  ~Runner() = default;

  // If set, `hook` is called with the stage after each record is durably
  // written: a test changes the spool between two records (no operation runs
  // between a merged and an answered record).
  void SetAfterStageRecorded(absl::AnyInvocable<void(std::string_view)> hook) {
    after_stage_recorded_ = std::move(hook);
  }

  // Recovers any unfinished work from main's own state (never from memory):
  // answers every work/ record that has no answers/ file.
  absl::Status Recover();

  // Takes the smallest-named file of incoming/, ignoring names starting with
  // '.', handles it completely, and returns false when incoming/ is empty.
  absl::StatusOr<bool> RunOne();

  // Recovers unfinished work and runs all incoming requests until empty.
  absl::Status RecoverAndRun();

  // An observer of the steps of WaitForRequest; the default does nothing.
  struct WaitHooks {
    // Runs right after each listing of incoming/, before it is looked at.
    absl::AnyInvocable<void()> after_listing = [] {};
    // Runs each time just before the wait blocks.
    absl::AnyInvocable<void()> before_read = [] {};
  };

  // Blocks until incoming/ holds a name that does not start with '.'. The
  // inotify(7) watch on incoming/ is set before it is listed, so a request
  // that arrives in between wakes the wait: an event, not a polling loop
  // (section 8a). incoming/ moved away fails it (FailedPrecondition): the
  // watch would follow the directory, not the name.
  absl::Status WaitForRequest(WaitHooks hooks);
  absl::Status WaitForRequest();

  // The runner's service (section 5.5): RecoverAndRun, then, for as long as
  // `keep_serving` says so, waits for a request and runs every one waiting.
  // An error stops it and is returned (fail-stop: the queue waits in
  // incoming/ for a human).
  absl::Status Serve(absl::AnyInvocable<bool()> keep_serving);

 private:
  // Runs incoming requests until incoming/ is empty.
  absl::Status RunAll();

  absl::Status RecordStage(const SpoolRequest &request, std::string_view stage,
                           std::string_view commit = "");
  absl::Status WriteAnswerAndCleanup(std::string_view id,
                                     std::string_view verdict,
                                     std::string_view reason,
                                     std::string_view output_tail,
                                     std::string_view incoming_filename);
  absl::Status HandleIncomingRequest(std::string_view filename);
  absl::Status HandleCheck(const SpoolRequest &request,
                           std::string_view filename);
  absl::Status HandleMerge(const SpoolRequest &request,
                           std::string_view filename);
  absl::Status HandleKeepRef(const SpoolRequest &request,
                             std::string_view filename);

  absl::Status RecoverWorkFile(std::string_view filename);
  absl::Status RecoverCheck(const SpoolRequest &request);
  absl::Status RecoverMerge(const SpoolRequest &request, std::string_view stage,
                            std::string_view commit);
  absl::Status RecoverKeepRef(const SpoolRequest &request,
                              std::string_view stage, std::string_view commit);

  std::string spool_dir_;
  std::string incoming_dir_;
  std::string work_dir_;
  std::string answers_dir_;
  Operations &operations_;
  RunnerOptions options_;
  absl::AnyInvocable<void(std::string_view)> after_stage_recorded_;
};

}  // namespace dcfs::spool

#endif  // DCFS_TOOLS_AGENTS_SPOOL_RUNNER_H_
