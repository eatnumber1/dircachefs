// SPDX-License-Identifier: MIT
#include "tools/agents/spool_runner.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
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

// Chosen: 32 KiB, room for many directory entries per getdents64 call; the
// loop reads until EOF, so any buffer size yields the same entries.
constexpr size_t kDirentBytes = 32768;

// Returns the domain error message of `status`: exempted by
// docs/style.md 1.6/1.7 for domain answers that the client reads.
std::string_view StatusToString(const absl::Status &status) {
  return status.message();
}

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

std::string WorkJson(const SpoolRequest &request, std::string_view stage) {
  std::string json =
      absl::StrCat(R"({"id":")", request.id(), R"(","stage":")", stage,
                   R"(","kind":")", request.kind(), R"(","lane":")",
                   request.lane(), R"(","branch":")", request.branch(), "\"");
  if (!request.name().empty()) {
    absl::StrAppend(&json, R"(,"name":")", request.name(), "\"");
  }
  absl::StrAppend(&json, "}");
  return json;
}

struct ParsedWorkRecord {
  std::string stage;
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
                                                std::string_view incoming_path,
                                                std::string_view id) {
  ASSIGN_OR_RETURN(std::string work_contents,
                   agents::ReadFileContents(work_path));
  absl::StatusOr<ParsedWorkRecord> record = ParseWorkRecord(work_contents, id);
  if (record.ok() && !record->stage.empty() && record->has_request) {
    return record;
  }

  std::string stage;
  if (record.ok()) {
    stage = record->stage;
  }

  absl::StatusOr<std::string> in_contents =
      agents::ReadFileContents(incoming_path);
  if (in_contents.ok()) {
    absl::StatusOr<SpoolRequest> parsed_in = ParseRequest(*in_contents);
    if (parsed_in.ok() && !stage.empty()) {
      ParsedWorkRecord loaded;
      loaded.stage = std::move(stage);
      loaded.request = *std::move(parsed_in);
      loaded.has_request = true;
      return loaded;
    }
  }

  return absl::DataLossError("unreadable work record");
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
                                 std::string_view stage) {
  std::string json = WorkJson(request, stage);
  RETURN_IF_ERROR(agents::WriteFileAtomically(
      work_dir_, absl::StrCat(request.id(), ".json"), json, kFileMode));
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
    answer.set_output_tail(std::string(output_tail));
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
  if (!operations_.IsFastForward(request)) {
    return WriteAnswerAndCleanup(request.id(), "refused",
                                 "tip is not a fast-forward of main: rebase",
                                 /*output_tail=*/"", filename);
  }
  Outcome outcome = operations_.MergeLaneCheck(request);
  if (!outcome.ok) {
    return WriteAnswerAndCleanup(
        request.id(), "refused",
        outcome.tail.empty() ? "merge_lane --check failed" : outcome.tail,
        outcome.tail, filename);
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
  if (!operations_.IsFastForward(request)) {
    return WriteAnswerAndCleanup(request.id(), "refused",
                                 "tip is not a fast-forward of main: rebase",
                                 /*output_tail=*/"", filename);
  }
  Outcome check_outcome = operations_.MergeLaneCheck(request);
  if (!check_outcome.ok) {
    return WriteAnswerAndCleanup(request.id(), "refused",
                                 check_outcome.tail.empty()
                                     ? "merge_lane --check failed"
                                     : check_outcome.tail,
                                 check_outcome.tail, filename);
  }
  RETURN_IF_ERROR(RecordStage(request, "checked"));
  if (options_.stop_after_stage == "checked") {
    return absl::AbortedError("stopped after stage checked");
  }

  Outcome merge_outcome = operations_.MergeLaneMerge(request);
  if (!merge_outcome.ok) {
    return WriteAnswerAndCleanup(request.id(), "refused",
                                 merge_outcome.tail.empty()
                                     ? "merge_lane failed; main is untouched"
                                     : merge_outcome.tail,
                                 merge_outcome.tail, filename);
  }
  RETURN_IF_ERROR(RecordStage(request, "fetched"));
  if (options_.stop_after_stage == "fetched") {
    return absl::AbortedError("stopped after stage fetched");
  }

  RETURN_IF_ERROR(RecordStage(request, "published"));
  if (options_.stop_after_stage == "published") {
    return absl::AbortedError("stopped after stage published");
  }

  absl::Status pub_status = operations_.PublishObjects(request);
  if (!pub_status.ok()) {
    return WriteAnswerAndCleanup(
        request.id(), "refused",
        absl::StrCat("PublishObjects failed: ", StatusToString(pub_status),
                     "; main is untouched"),
        /*output_tail=*/"", filename);
  }

  absl::Status ff_status = operations_.FastForwardMain(request);
  if (!ff_status.ok()) {
    return WriteAnswerAndCleanup(
        request.id(), "refused",
        absl::StrCat("FastForwardMain failed: ", StatusToString(ff_status),
                     "; objects in main, ref not moved"),
        /*output_tail=*/"", filename);
  }

  RETURN_IF_ERROR(RecordStage(request, "merged"));
  if (options_.stop_after_stage == "merged") {
    return absl::AbortedError("stopped after stage merged");
  }

  RETURN_IF_ERROR(RecordStage(request, "answered"));
  if (options_.stop_after_stage == "answered") {
    return absl::AbortedError("stopped after stage answered");
  }

  return WriteAnswerAndCleanup(request.id(), "granted", /*reason=*/"",
                               merge_outcome.tail, filename);
}

absl::Status Runner::HandleKeepRef(const SpoolRequest &request,
                                   std::string_view filename) {
  absl::Status fetch_status = operations_.KeepFetch(request);
  if (!fetch_status.ok()) {
    return WriteAnswerAndCleanup(
        request.id(), "refused",
        absl::StrCat("KeepFetch failed: ", StatusToString(fetch_status),
                     "; main is untouched"),
        /*output_tail=*/"", filename);
  }
  RETURN_IF_ERROR(RecordStage(request, "keep_fetched"));
  if (options_.stop_after_stage == "keep_fetched") {
    return absl::AbortedError("stopped after stage keep_fetched");
  }

  absl::Status ref_status = operations_.KeepRef(request);
  if (!ref_status.ok()) {
    return WriteAnswerAndCleanup(
        request.id(), "refused",
        absl::StrCat("KeepRef failed: ", StatusToString(ref_status),
                     "; objects in main, ref not created"),
        /*output_tail=*/"", filename);
  }

  RETURN_IF_ERROR(RecordStage(request, "answered"));
  if (options_.stop_after_stage == "answered") {
    return absl::AbortedError("stopped after stage answered");
  }

  return WriteAnswerAndCleanup(request.id(), "granted", /*reason=*/"",
                               /*output_tail=*/"", filename);
}

absl::Status Runner::HandleIncomingRequest(std::string_view filename) {
  std::string_view stem = filename;
  if (stem.ends_with(".json")) {
    stem.remove_suffix(kJsonExtensionLength);
  }
  std::string incoming_path = absl::StrCat(incoming_dir_, "/", filename);
  ASSIGN_OR_RETURN(std::string contents,
                   agents::ReadFileContents(incoming_path));

  absl::StatusOr<SpoolRequest> parsed = ParseRequest(contents);
  if (!parsed.ok()) {
    if (IsValidId(stem)) {
      return WriteAnswerAndCleanup(stem, "refused",
                                   StatusToString(parsed.status()),
                                   /*output_tail=*/"", filename);
    }
    std::string bad_path = absl::StrCat(work_dir_, "/bad-", stem);
    RETURN_IF_ERROR(syscalls::rename(incoming_path, bad_path));
    return absl::OkStatus();
  }

  const SpoolRequest &request = *parsed;
  absl::Status id_status = CheckIdMatchesStem(request, stem);
  if (!id_status.ok()) {
    if (IsValidId(stem)) {
      return WriteAnswerAndCleanup(stem, "refused", StatusToString(id_status),
                                   /*output_tail=*/"", filename);
    }
    std::string bad_path = absl::StrCat(work_dir_, "/bad-", stem);
    RETURN_IF_ERROR(syscalls::rename(incoming_path, bad_path));
    return absl::OkStatus();
  }

  absl::Status repo_status = CheckAgainstRepos(request, operations_);
  if (!repo_status.ok()) {
    return WriteAnswerAndCleanup(request.id(), "refused",
                                 StatusToString(repo_status),
                                 /*output_tail=*/"", filename);
  }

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
                                    std::string_view stage) {
  if (operations_.MainHasKeepRef(request)) {
    return WriteAnswerAndCleanup(request.id(), "granted", /*reason=*/"",
                                 /*output_tail=*/"",
                                 absl::StrCat(request.id(), ".json"));
  }
  if (stage == "keep_fetched" || operations_.MainHasObjects(request)) {
    absl::Status s = operations_.KeepRef(request);
    if (!s.ok()) {
      return WriteAnswerAndCleanup(request.id(), "refused", StatusToString(s),
                                   /*output_tail=*/"",
                                   absl::StrCat(request.id(), ".json"));
    }
    return WriteAnswerAndCleanup(request.id(), "granted", /*reason=*/"",
                                 /*output_tail=*/"",
                                 absl::StrCat(request.id(), ".json"));
  }
  return WriteAnswerAndCleanup(
      request.id(), "refused",
      "the runner restarted; main is unchanged; submit again",
      /*output_tail=*/"", absl::StrCat(request.id(), ".json"));
}

absl::Status Runner::RecoverMerge(const SpoolRequest &request,
                                  std::string_view stage) {
  if (operations_.MainAtCommit(request)) {
    RETURN_IF_ERROR(RecordStage(request, "merged"));
    return WriteAnswerAndCleanup(request.id(), "granted", /*reason=*/"",
                                 /*output_tail=*/"",
                                 absl::StrCat(request.id(), ".json"));
  }
  bool completes = (stage == "published") ||
                   (stage == "fetched" && operations_.MainHasObjects(request));
  if (completes) {
    absl::Status s = operations_.FastForwardMain(request);
    if (!s.ok()) {
      return WriteAnswerAndCleanup(request.id(), "refused", StatusToString(s),
                                   /*output_tail=*/"",
                                   absl::StrCat(request.id(), ".json"));
    }
    RETURN_IF_ERROR(RecordStage(request, "merged"));
    return WriteAnswerAndCleanup(request.id(), "granted", /*reason=*/"",
                                 /*output_tail=*/"",
                                 absl::StrCat(request.id(), ".json"));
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

  absl::StatusOr<ParsedWorkRecord> record =
      LoadWorkRecord(work_path, incoming_path, id);
  if (!record.ok()) {
    std::string bad_path = absl::StrCat(work_dir_, "/bad-", stem);
    syscalls::rename(work_path, bad_path).IgnoreError();
    return absl::DataLossError(
        absl::StrCat("unreadable work record: ", filename));
  }

  if (record->request.kind() == "check") {
    return RecoverCheck(record->request);
  }
  if (record->request.kind() == "keep_ref") {
    return RecoverKeepRef(record->request, record->stage);
  }
  if (record->request.kind() == "merge") {
    return RecoverMerge(record->request, record->stage);
  }

  return InvalidArgumentErrorBuilder()
         << "unknown kind in work record: " << record->request.kind();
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
    return absl::DataLossError(absl::StrCat("unreadable work record(s) found: ",
                                            absl::StrJoin(bad_records, ", ")));
  }
  return absl::OkStatus();
}

absl::Status Runner::RecoverAndRun() {
  RETURN_IF_ERROR(Recover());
  bool ran = true;
  while (ran) {
    ASSIGN_OR_RETURN(ran, RunOne());
  }
  return absl::OkStatus();
}

}  // namespace dcfs::spool
