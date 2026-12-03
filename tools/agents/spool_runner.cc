// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/spool_runner.h"

#include <fcntl.h>
#include <linux/fs.h>      // RENAME_NOREPLACE
#include <linux/limits.h>  // NAME_MAX
#include <sys/file.h>      // LOCK_EX, LOCK_NB
#include <sys/inotify.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/crc/crc32c.h"
#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_flock.h"
#include "google/protobuf/json/json.h"
#include "google/protobuf/struct.pb.h"
#include "tools/agents/atomic_file.h"
#include "tools/agents/spool.pb.h"
#include "tools/agents/spool_protocol.h"

namespace dcfs::spool {
namespace {

// The permissions of created spool files (rw-r--r--) and directories
// (rwx------) as specified in
// docs/plan/notes/lane-containment-deploy-2026-10-31.md, section 8a.
constexpr mode_t kFileMode = 0644;
constexpr mode_t kDirMode = 0700;

// The length of the ".json" extension.
constexpr size_t kJsonExtensionLength = 5;

// The maximum length of an entry's stem preserved in work/bad-<stem> so that
// the destination name never exceeds NAME_MAX (255 bytes).
constexpr size_t kMaxBadStemBytes = 64;

// The maximum bytes preserved in output_tail for an answer (section 8a).
constexpr size_t kMaxOutputTailBytes = 4096;

// Chosen: 32 KiB, room for many directory entries per getdents64 call; the
// loop reads until EOF, so any buffer size yields the same entries.
constexpr size_t kDirentBytes = 32768;

// Git object ID lengths: 40 hex digits for SHA-1, 64 hex digits for SHA-256
// (git documentation, "Object names").
constexpr size_t kSha1HexDigits = 40;
constexpr size_t kSha256HexDigits = 64;

// Returns the domain error message of `status`: exempted by
// docs/style.md 1.6/1.7 for domain answers that the client reads.
std::string_view StatusToString(const absl::Status &status) {
  return status.message();
}

bool IsCommitSha(std::string_view commit) {
  return (commit.size() == kSha1HexDigits ||
          commit.size() == kSha256HexDigits) &&
         absl::c_all_of(
             commit, [](unsigned char c) { return absl::ascii_isxdigit(c); });
}

bool IsValidStageForKind(std::string_view kind, std::string_view stage,
                         std::string_view commit) {
  if (kind == "check") {
    return stage == "taken" || stage == "checked";
  }
  if (kind == "merge") {
    if (stage == "taken" || stage == "checked") {
      return true;
    }
    if (stage == "fetched" || stage == "published" || stage == "merged" ||
        stage == "answered") {
      return IsCommitSha(commit);
    }
    return false;
  }
  if (kind == "keep_ref") {
    if (stage == "taken") {
      return true;
    }
    if (stage == "keep_fetched" || stage == "answered") {
      return IsCommitSha(commit);
    }
    return false;
  }
  return false;
}

std::string BadEntryName(std::string_view name) {
  if (name.size() > kMaxBadStemBytes) {
    uint32_t crc = static_cast<uint32_t>(absl::ComputeCrc32c(name));
    return absl::StrCat("bad-", name.substr(0, kMaxBadStemBytes), "-",
                        absl::Hex(crc, absl::kZeroPad8));
  }
  return absl::StrCat("bad-", name);
}

// Whether a FailedPrecondition status is a repository refusal from
// CheckAgainstRepos (section 8a, "Validation") rather than a git failure.
bool IsRepositoryRefusal(const absl::Status &status) {
  std::string_view msg = StatusToString(status);
  return absl::StrContains(msg, "is not a clone") ||
         absl::StrContains(msg, "has no branch") ||
         absl::StrContains(msg, "already has a branch keep-");
}

}  // namespace

absl::Status MoveAsideToBad(std::string_view source_path, std::string_view name,
                            std::string_view work_dir) {
  std::string bad_name = BadEntryName(name);
  std::string bad_path = absl::StrCat(work_dir, "/", bad_name);
  absl::Status rename_status = backing::Renameat2(
      DirFd::Cwd(), source_path, DirFd::Cwd(), bad_path, RENAME_NOREPLACE);
  if (rename_status.ok() || absl::IsNotFound(rename_status)) {
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(std::string holder_dir,
                   syscalls::mkdtemp(absl::StrCat(bad_path, "-XXXXXX")));
  return syscalls::rename(source_path, absl::StrCat(holder_dir, "/entry"));
}

namespace {

absl::Status EnsureSpoolDirectories(std::string_view spool_dir,
                                    std::string_view incoming_dir,
                                    std::string_view work_dir,
                                    std::string_view answers_dir) {
  for (std::string_view dir :
       {spool_dir, incoming_dir, work_dir, answers_dir}) {
    absl::Status status = syscalls::mkdir(dir, kDirMode);
    if (!status.ok()) {
      if (absl::IsAlreadyExists(status)) {
        continue;
      }
      return status;
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<std::string>> ListDirectory(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(path, O_RDONLY | O_DIRECTORY));
  std::vector<std::string> entries;
  std::vector<char> buf(kDirentBytes);
  ssize_t n = 0;
  do {
    ASSIGN_OR_RETURN(n, backing::Getdents64(fd, buf.data(), buf.size()));
    for (ssize_t pos = 0; pos < n;) {
      const auto *entry =
          reinterpret_cast<const syscalls::linux_dirent64 *>(buf.data() + pos);
      pos += entry->d_reclen;
      std::string_view name(entry->d_name);
      if (name != "." && name != "..") {
        entries.emplace_back(name);
      }
    }
  } while (n > 0);
  absl::c_sort(entries);
  return entries;
}

// Whether incoming/'s `entries` hold a request: a name that does not start
// with '.', which a client's temporary file does (section 5.3).
bool HasRequest(const std::vector<std::string> &entries) {
  return absl::c_any_of(entries, [](const std::string &entry) {
    return !entry.starts_with('.');
  });
}

std::string WorkJson(const SpoolRequest &request, std::string_view stage,
                     std::string_view commit = "") {
  std::string json =
      absl::StrCat(R"({"id":")", request.id(), R"(","stage":")", stage,
                   R"(","kind":")", request.kind(), R"(","lane":")",
                   request.lane(), R"(","branch":")", request.branch(), "\"");
  if (!request.name().empty()) {
    absl::StrAppend(&json, R"(,"name":")", request.name(), "\"");
  }
  if (!commit.empty()) {
    absl::StrAppend(&json, R"(,"commit":")", commit, "\"");
  }
  absl::StrAppend(&json, "}");
  return json;
}

struct ParsedWorkRecord {
  std::string stage;
  std::string commit;
  SpoolRequest request;
  bool has_request = false;
};

absl::StatusOr<ParsedWorkRecord> ParseWorkRecord(std::string_view json,
                                                 std::string_view id) {
  google::protobuf::Struct object;
  absl::Status parse_work =
      google::protobuf::json::JsonStringToMessage(json, &object);
  if (!parse_work.ok()) {
    return parse_work;
  }

  ParsedWorkRecord record;
  auto it_stage = object.fields().find("stage");
  if (it_stage != object.fields().end() &&
      it_stage->second.kind_case() == google::protobuf::Value::kStringValue) {
    record.stage = it_stage->second.string_value();
  }

  auto it_commit = object.fields().find("commit");
  if (it_commit != object.fields().end() &&
      it_commit->second.kind_case() == google::protobuf::Value::kStringValue) {
    record.commit = it_commit->second.string_value();
  }

  auto it_kind = object.fields().find("kind");
  if (it_kind != object.fields().end() &&
      it_kind->second.kind_case() == google::protobuf::Value::kStringValue) {
    record.request.set_id(std::string(id));
    record.request.set_kind(it_kind->second.string_value());
    auto it_lane = object.fields().find("lane");
    if (it_lane != object.fields().end()) {
      record.request.set_lane(it_lane->second.string_value());
    }
    auto it_branch = object.fields().find("branch");
    if (it_branch != object.fields().end()) {
      record.request.set_branch(it_branch->second.string_value());
    }
    auto it_name = object.fields().find("name");
    if (it_name != object.fields().end()) {
      record.request.set_name(it_name->second.string_value());
    }
    record.has_request = true;
  }

  return record;
}

absl::StatusOr<ParsedWorkRecord> LoadWorkRecord(std::string_view work_path,
                                                std::string_view id) {
  ASSIGN_OR_RETURN(std::string work_contents,
                   agents::ReadFileContents(work_path));
  ASSIGN_OR_RETURN(ParsedWorkRecord record, ParseWorkRecord(work_contents, id));
  if (!record.has_request ||
      !IsValidStageForKind(record.request.kind(), record.stage,
                           record.commit)) {
    return absl::StatusBuilder(absl::StatusCode::kDataLoss)
           << "incomplete work record";
  }
  RETURN_IF_ERROR(CheckFields(record.request));
  return record;
}

}  // namespace

Runner::Runner(std::string_view spool_dir, Operations &operations,
               RunnerOptions options)
    : spool_dir_(spool_dir),
      incoming_dir_(absl::StrCat(spool_dir, "/incoming")),
      work_dir_(absl::StrCat(spool_dir, "/work")),
      answers_dir_(absl::StrCat(spool_dir, "/answers")),
      operations_(operations),
      options_(std::move(options)) {}

absl::Status Runner::RecordStage(const SpoolRequest &request,
                                 std::string_view stage,
                                 std::string_view commit) {
  std::string json = WorkJson(request, stage, commit);
  RETURN_IF_ERROR(agents::WriteFileAtomically(
      work_dir_, absl::StrCat(request.id(), ".json"), json, kFileMode));
  if (after_stage_recorded_) {
    after_stage_recorded_(stage);
  }
  return absl::OkStatus();
}

absl::Status Runner::WriteAnswerAndCleanup(std::string_view id,
                                           std::string_view verdict,
                                           std::string_view reason,
                                           std::string_view output_tail,
                                           std::string_view incoming_filename) {
  SpoolAnswer answer;
  answer.set_id(std::string(id));
  answer.set_verdict(std::string(verdict));
  if (!reason.empty()) {
    answer.set_reason(std::string(reason));
  }
  if (!output_tail.empty()) {
    if (output_tail.size() > kMaxOutputTailBytes) {
      answer.set_output_tail(std::string(
          output_tail.substr(output_tail.size() - kMaxOutputTailBytes)));
    } else {
      answer.set_output_tail(std::string(output_tail));
    }
  }
  ASSIGN_OR_RETURN(std::string answer_json, AnswerJson(answer));
  RETURN_IF_ERROR(agents::WriteFileAtomically(
      answers_dir_, absl::StrCat(id, ".json"), answer_json, kFileMode));

  std::string in_path = absl::StrCat(incoming_dir_, "/", incoming_filename);
  syscalls::unlink(in_path).IgnoreError();
  std::string work_path = absl::StrCat(work_dir_, "/", id, ".json");
  syscalls::unlink(work_path).IgnoreError();
  return absl::OkStatus();
}

absl::Status Runner::HandleCheck(const SpoolRequest &request,
                                 std::string_view filename) {
  ASSIGN_OR_RETURN(bool is_ff, operations_.IsFastForward(request));
  if (!is_ff) {
    return WriteAnswerAndCleanup(request.id(), "refused",
                                 "tip is not a fast-forward of main: rebase",
                                 /*output_tail=*/"", filename);
  }
  ASSIGN_OR_RETURN(Outcome outcome, operations_.MergeLaneCheck(request));
  if (!outcome.ok) {
    return WriteAnswerAndCleanup(request.id(), "refused",
                                 "merge_lane --check failed", outcome.tail,
                                 filename);
  }
  RETURN_IF_ERROR(RecordStage(request, "checked"));
  if (options_.stop_after_stage == "checked") {
    return absl::AbortedError("stopped after stage checked");
  }
  return WriteAnswerAndCleanup(request.id(), "granted", /*reason=*/"",
                               outcome.tail, filename);
}

absl::Status Runner::HandleMerge(const SpoolRequest &request,
                                 std::string_view filename) {
  ASSIGN_OR_RETURN(bool is_ff, operations_.IsFastForward(request));
  if (!is_ff) {
    return WriteAnswerAndCleanup(request.id(), "refused",
                                 "tip is not a fast-forward of main: rebase",
                                 /*output_tail=*/"", filename);
  }
  ASSIGN_OR_RETURN(Outcome check_outcome, operations_.MergeLaneCheck(request));
  if (!check_outcome.ok) {
    return WriteAnswerAndCleanup(request.id(), "refused",
                                 "merge_lane --check failed",
                                 check_outcome.tail, filename);
  }
  RETURN_IF_ERROR(RecordStage(request, "checked"));
  if (options_.stop_after_stage == "checked") {
    return absl::AbortedError("stopped after stage checked");
  }

  Outcome merge_outcome = operations_.MergeLaneMerge(request);
  if (!merge_outcome.ok || !IsCommitSha(merge_outcome.commit)) {
    return WriteAnswerAndCleanup(request.id(), "refused",
                                 "merge_lane failed; main is untouched",
                                 merge_outcome.tail, filename);
  }
  RETURN_IF_ERROR(RecordStage(request, "fetched", merge_outcome.commit));
  if (options_.stop_after_stage == "fetched") {
    return absl::AbortedError("stopped after stage fetched");
  }

  RETURN_IF_ERROR(RecordStage(request, "published", merge_outcome.commit));
  if (options_.stop_after_stage == "published") {
    return absl::AbortedError("stopped after stage published");
  }

  RETURN_IF_ERROR(operations_.PublishObjects(request, merge_outcome.commit));

  RETURN_IF_ERROR(operations_.FastForwardMain(request, merge_outcome.commit));

  RETURN_IF_ERROR(RecordStage(request, "merged", merge_outcome.commit));
  if (options_.stop_after_stage == "merged") {
    return absl::AbortedError("stopped after stage merged");
  }

  RETURN_IF_ERROR(RecordStage(request, "answered", merge_outcome.commit));
  if (options_.stop_after_stage == "answered") {
    return absl::AbortedError("stopped after stage answered");
  }

  return WriteAnswerAndCleanup(request.id(), "granted", /*reason=*/"",
                               merge_outcome.tail, filename);
}

absl::Status Runner::HandleKeepRef(const SpoolRequest &request,
                                   std::string_view filename) {
  absl::StatusOr<std::string> fetch_outcome = operations_.KeepFetch(request);
  if (!fetch_outcome.ok() || !IsCommitSha(*fetch_outcome)) {
    return WriteAnswerAndCleanup(
        request.id(), "refused",
        absl::StrCat("KeepFetch failed: ",
                     StatusToString(fetch_outcome.status())),
        /*output_tail=*/"", filename);
  }
  std::string commit = *std::move(fetch_outcome);
  RETURN_IF_ERROR(RecordStage(request, "keep_fetched", commit));
  if (options_.stop_after_stage == "keep_fetched") {
    return absl::AbortedError("stopped after stage keep_fetched");
  }

  RETURN_IF_ERROR(operations_.KeepRef(request, commit));

  RETURN_IF_ERROR(RecordStage(request, "answered", commit));
  if (options_.stop_after_stage == "answered") {
    return absl::AbortedError("stopped after stage answered");
  }

  return WriteAnswerAndCleanup(request.id(), "granted", /*reason=*/"",
                               /*output_tail=*/"", filename);
}

absl::Status Runner::HandleIncomingRequest(std::string_view filename) {
  std::string incoming_path = absl::StrCat(incoming_dir_, "/", filename);
  std::string_view stem = filename;
  if (stem.ends_with(".json")) {
    stem.remove_suffix(kJsonExtensionLength);
  }
  if (!filename.ends_with(".json") || !IsValidId(stem)) {
    return MoveAsideToBad(incoming_path, stem, work_dir_);
  }

  std::string answer_path = absl::StrCat(answers_dir_, "/", stem, ".json");
  if (syscalls::stat(answer_path).ok()) {
    std::string work_path = absl::StrCat(work_dir_, "/", stem, ".json");
    syscalls::unlink(work_path).IgnoreError();
    if (syscalls::unlink(incoming_path).ok()) {
      return absl::OkStatus();
    }
    return MoveAsideToBad(incoming_path, stem, work_dir_);
  }

  absl::StatusOr<std::string> contents =
      agents::ReadBoundedRegularFile(incoming_path, kMaxRequestBytes);
  if (!contents.ok()) {
    return MoveAsideToBad(incoming_path, stem, work_dir_);
  }

  absl::StatusOr<SpoolRequest> parsed = ParseRequest(*contents);
  if (!parsed.ok()) {
    return WriteAnswerAndCleanup(stem, "refused",
                                 StatusToString(parsed.status()),
                                 /*output_tail=*/"", filename);
  }

  const SpoolRequest &request = *parsed;
  absl::Status id_status = CheckIdMatchesStem(request, stem);
  if (!id_status.ok()) {
    return WriteAnswerAndCleanup(stem, "refused", StatusToString(id_status),
                                 /*output_tail=*/"", filename);
  }

  absl::Status repo_status = CheckAgainstRepos(request, operations_);
  // The fields were checked when the request was parsed, so CheckAgainstRepos
  // refuses only by a FailedPrecondition; any other status is an error of the
  // repositories' view.
  if (absl::IsFailedPrecondition(repo_status) &&
      IsRepositoryRefusal(repo_status)) {
    return WriteAnswerAndCleanup(request.id(), "refused",
                                 StatusToString(repo_status),
                                 /*output_tail=*/"", filename);
  }
  RETURN_IF_ERROR(repo_status);

  RETURN_IF_ERROR(RecordStage(request, "taken"));
  if (options_.stop_after_stage == "taken") {
    return absl::AbortedError("stopped after stage taken");
  }

  if (request.kind() == "check") {
    return HandleCheck(request, filename);
  }
  if (request.kind() == "keep_ref") {
    return HandleKeepRef(request, filename);
  }
  return HandleMerge(request, filename);
}

absl::Status Runner::RecoverCheck(const SpoolRequest &request) {
  return WriteAnswerAndCleanup(
      request.id(), "refused", "the runner restarted; ask again",
      /*output_tail=*/"", absl::StrCat(request.id(), ".json"));
}

absl::Status Runner::RecoverKeepRef(const SpoolRequest &request,
                                    std::string_view stage,
                                    std::string_view commit) {
  if (stage == "taken") {
    return WriteAnswerAndCleanup(
        request.id(), "refused",
        "the runner restarted; main is unchanged; submit again",
        /*output_tail=*/"", absl::StrCat(request.id(), ".json"));
  }
  ASSIGN_OR_RETURN(bool kept, operations_.MainHasKeepRef(request, commit));
  if (kept) {
    return WriteAnswerAndCleanup(request.id(), "granted", /*reason=*/"",
                                 /*output_tail=*/"",
                                 absl::StrCat(request.id(), ".json"));
  }
  RETURN_IF_ERROR(operations_.KeepRef(request, commit));
  return WriteAnswerAndCleanup(request.id(), "granted", /*reason=*/"",
                               /*output_tail=*/"",
                               absl::StrCat(request.id(), ".json"));
}

absl::Status Runner::RecoverMerge(const SpoolRequest &request,
                                  std::string_view stage,
                                  std::string_view commit) {
  if (stage == "taken" || stage == "checked") {
    return WriteAnswerAndCleanup(
        request.id(), "refused",
        "the runner restarted; main is unchanged; submit again",
        /*output_tail=*/"", absl::StrCat(request.id(), ".json"));
  }
  ASSIGN_OR_RETURN(bool at_commit, operations_.MainAtCommit(request, commit));
  if (at_commit) {
    RETURN_IF_ERROR(RecordStage(request, "merged", commit));
    return WriteAnswerAndCleanup(request.id(), "granted", /*reason=*/"",
                                 /*output_tail=*/"",
                                 absl::StrCat(request.id(), ".json"));
  }
  if (stage == "merged" || stage == "answered") {
    // The record says the fast-forward happened, and main is not at the
    // commit: it moved since, or the ref update was lost. Refusing "main is
    // unchanged" would be a guess (plan note, R9); the operator looks.
    return absl::StatusBuilder(absl::StatusCode::kDataLoss)
           << "the work record of " << request.id() << " is at " << stage
           << ", but main is not at " << commit << ": the operator must look";
  }
  if (stage == "published") {
    ASSIGN_OR_RETURN(bool has_objects,
                     operations_.MainHasObjects(request, commit));
    if (has_objects) {
      // A runner killed inside `git merge` in main leaves main's index and
      // files part way to the commit, the ref not moved: the check for
      // uncommitted changes refuses that on every restart (section 8a).
      RETURN_IF_ERROR(operations_.FastForwardMain(request, commit))
          << "the restart cannot finish the fast-forward of main to " << commit
          << ": if a runner was killed inside git merge there, main's files "
             "are part way to it, and the operator must finish or undo that "
             "merge in main, then restart the runner";
      RETURN_IF_ERROR(RecordStage(request, "merged", commit));
      return WriteAnswerAndCleanup(request.id(), "granted", /*reason=*/"",
                                   /*output_tail=*/"",
                                   absl::StrCat(request.id(), ".json"));
    }
  }
  return WriteAnswerAndCleanup(
      request.id(), "refused",
      "the runner restarted; main is unchanged; submit again",
      /*output_tail=*/"", absl::StrCat(request.id(), ".json"));
}

absl::Status Runner::RecoverWorkFile(std::string_view filename) {
  std::string_view stem = filename;
  if (stem.ends_with(".json")) {
    stem.remove_suffix(kJsonExtensionLength);
  }
  std::string id(stem);

  std::string answer_path = absl::StrCat(answers_dir_, "/", id, ".json");
  std::string work_path = absl::StrCat(work_dir_, "/", filename);
  std::string incoming_path = absl::StrCat(incoming_dir_, "/", id, ".json");

  // A restart looks at answers/ID.json before acting on a work/ entry (a crash
  // during cleanup of an answered request); an answered request is not answered
  // twice.
  if (syscalls::stat(answer_path).ok()) {
    syscalls::unlink(work_path).IgnoreError();
    syscalls::unlink(incoming_path).IgnoreError();
    return absl::OkStatus();
  }

  absl::StatusOr<ParsedWorkRecord> record = LoadWorkRecord(work_path, id);
  if (!record.ok()) {
    MoveAsideToBad(work_path, stem, work_dir_).IgnoreError();
    return absl::StatusBuilder(absl::StatusCode::kDataLoss)
           << "unreadable work record: " << filename;
  }

  if (record->request.kind() == "check") {
    return RecoverCheck(record->request);
  }
  if (record->request.kind() == "keep_ref") {
    return RecoverKeepRef(record->request, record->stage, record->commit);
  }
  return RecoverMerge(record->request, record->stage, record->commit);
}

absl::StatusOr<bool> Runner::RunOne() {
  RETURN_IF_ERROR(EnsureSpoolDirectories(spool_dir_, incoming_dir_, work_dir_,
                                         answers_dir_));
  ASSIGN_OR_RETURN(std::vector<std::string> entries,
                   ListDirectory(incoming_dir_));

  std::string candidate;
  for (const std::string &entry : entries) {
    if (entry.starts_with(".")) continue;
    candidate = entry;
    break;
  }
  if (candidate.empty()) {
    return false;
  }

  RETURN_IF_ERROR(HandleIncomingRequest(candidate));
  return true;
}

absl::Status Runner::Recover() {
  RETURN_IF_ERROR(EnsureSpoolDirectories(spool_dir_, incoming_dir_, work_dir_,
                                         answers_dir_));
  ASSIGN_OR_RETURN(std::vector<std::string> entries, ListDirectory(work_dir_));

  std::vector<std::string> bad_records;

  for (const std::string &entry : entries) {
    if (entry.starts_with(".") || entry.starts_with("bad-")) {
      continue;
    }
    absl::Status s = RecoverWorkFile(entry);
    if (!s.ok()) {
      bad_records.push_back(absl::StrCat(entry, ": ", s));
    }
  }

  if (!bad_records.empty()) {
    return absl::StatusBuilder(absl::StatusCode::kDataLoss)
           << "work record(s) not recovered: "
           << absl::StrJoin(bad_records, ", ");
  }
  return absl::OkStatus();
}

absl::Status Runner::RunAll() {
  bool ran = true;
  while (ran) {
    ASSIGN_OR_RETURN(ran, RunOne());
  }
  return absl::OkStatus();
}

absl::Status Runner::RecoverAndRun() {
  RETURN_IF_ERROR(Recover());
  return RunAll();
}

absl::Status Runner::WaitForRequest(WaitHooks hooks) {
  ASSIGN_OR_RETURN(FileDescriptor inotify, syscalls::inotify_init1(0));
  // A client renames its request into place (IN_MOVED_TO); IN_CREATE wakes the
  // wait for a file written in place too. A watch the kernel removes (incoming/
  // deleted) sends IN_IGNORED, and the listing that follows fails. incoming/
  // renamed sends IN_MOVE_SELF ("Watched file/directory was itself moved").
  RETURN_IF_ERROR(
      syscalls::inotify_add_watch(inotify, incoming_dir_,
                                  IN_CREATE | IN_MOVED_TO | IN_MOVE_SELF)
          .status());
  // Ends at a request or an error: each pass lists incoming/, then blocks on
  // its events (no timer).
  for (;;) {
    ASSIGN_OR_RETURN(std::vector<std::string> entries,
                     ListDirectory(incoming_dir_));
    hooks.after_listing();
    if (HasRequest(entries)) return absl::OkStatus();
    hooks.before_read();
    // The events only say that incoming/ changed; the listing is what counts,
    // so they are dropped, but for a move of incoming/ itself. The size reads
    // "at least one event" (inotify(7)); the read blocks until there is one,
    // and returns whole events, each followed by its `len` bytes of name.
    alignas(struct inotify_event) char
        events[sizeof(struct inotify_event) + NAME_MAX + 1];
    ASSIGN_OR_RETURN(size_t n, backing::Read(inotify, events, sizeof(events)));
    for (size_t pos = 0; pos < n;) {
      const auto *event =
          reinterpret_cast<const struct inotify_event *>(events + pos);
      if ((event->mask & IN_MOVE_SELF) != 0) {
        return FailedPreconditionErrorBuilder()
               << "incoming/ was moved away from " << incoming_dir_;
      }
      pos += sizeof(struct inotify_event) + event->len;
    }
  }
}

absl::Status Runner::WaitForRequest() { return WaitForRequest(WaitHooks{}); }

absl::Status Runner::Serve(absl::AnyInvocable<bool()> keep_serving) {
  RETURN_IF_ERROR(RecoverAndRun());
  while (keep_serving()) {
    RETURN_IF_ERROR(WaitForRequest());
    RETURN_IF_ERROR(RunAll());
  }
  return absl::OkStatus();
}

absl::StatusOr<FileDescriptor> LockSpool(std::string_view spool_dir) {
  std::string path = absl::StrCat(spool_dir, "/spool.lock");
  // O_CLOEXEC: the git and merge_lane children do not inherit the lock.
  ASSIGN_OR_RETURN(
      FileDescriptor lock,
      syscalls::open(path, O_RDWR | O_CREAT | O_CLOEXEC, kFileMode));
  // LOCK_NB: flock(2) fails with EWOULDBLOCK, the refusal, instead of
  // waiting for the other runner. Any other error (flock(2): EINTR, EINVAL,
  // ENOLCK) is no other runner, and is passed on as it is.
  absl::Status locked = syscalls::flock(lock, LOCK_EX | LOCK_NB);
  if (StatusToErrno(locked) == EWOULDBLOCK) {
    return FailedPreconditionErrorBuilder()
           << "another runner holds " << path << ": " << locked;
  }
  RETURN_IF_ERROR(locked);
  return lock;
}

}  // namespace dcfs::spool
