// SPDX-License-Identifier: MIT
#include "tools/agents/foreman_outbox.h"

#include <fcntl.h>
#include <sys/types.h>

#include <array>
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
#include "absl/strings/strip.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "google/protobuf/json/json.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_io.h"
#include "tools/agents/foreman_journal.h"

namespace dcfs::foreman {
namespace {

// File creation modes for outbox messages and directory.
constexpr mode_t kFileMode = 0644;
constexpr mode_t kDirMode = 0755;

// Buffer sized to read directory entries in one batch.
constexpr size_t kGetdentsBufferSize = 4096;

// Buffer sized to read small JSON message payloads in chunks.
constexpr size_t kReadChunkSize = 4096;

absl::StatusOr<std::string> ReadFileContents(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  std::string contents;
  std::array<char, kReadChunkSize> chunk{};
  while (true) {
    ASSIGN_OR_RETURN(ssize_t n, backing::Read(fd, chunk.data(), chunk.size()));
    if (n == 0) break;
    contents.append(chunk.data(), static_cast<size_t>(n));
  }
  return contents;
}

absl::Status WriteDurableFile(std::string_view tmp_path,
                              std::string_view final_path,
                              std::string_view dir_path,
                              std::string_view data) {
  // fsync(2): ensures modified in-core data is flushed to disk before rename.
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      syscalls::open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, kFileMode));
  RETURN_IF_ERROR(WriteAll(fd, data));
  RETURN_IF_ERROR(backing::Fsync(fd));
  RETURN_IF_ERROR(fd.Close());

  // rename(2): atomically places the durably written file into final position.
  RETURN_IF_ERROR(syscalls::rename(tmp_path, final_path));

  // fsync(2) on the directory ensures the new directory entry is persisted.
  ASSIGN_OR_RETURN(FileDescriptor dir_fd,
                   syscalls::open(dir_path, O_RDONLY | O_DIRECTORY));
  return backing::Fsync(dir_fd);
}

}  // namespace

std::string Outbox::MessagePath(const std::string &id) const {
  return absl::StrCat(outbox_dir_, "/", id, ".json");
}

std::string Outbox::TempPath(const std::string &id) const {
  return absl::StrCat(outbox_dir_, "/.", id, ".tmp");
}

absl::StatusOr<Outbox> Outbox::Open(std::string outbox_dir, Journal *journal) {
  absl::Status mkdir_status = syscalls::mkdir(outbox_dir, kDirMode);
  if (!mkdir_status.ok() && !absl::IsAlreadyExists(mkdir_status)) {
    return mkdir_status;
  }
  return Outbox(std::move(outbox_dir), journal);
}

absl::Status Outbox::Enqueue(const OutboxMessage &message) {
  OutboxEntry entry;
  entry.set_id(message.id);
  entry.set_route(message.route);
  entry.set_body(message.body);

  std::string json;
  RETURN_IF_ERROR(google::protobuf::json::MessageToJsonString(entry, &json));

  std::string tmp_path = TempPath(message.id);
  std::string final_path = MessagePath(message.id);
  return WriteDurableFile(tmp_path, final_path, outbox_dir_, json);
}

absl::Status Outbox::Deliver(const std::string &id,
                             DeliveryTransport &transport) {
  ASSIGN_OR_RETURN(OutboxMessage msg, Read(id));

  // Routing validation: formal/foreman.tla (Owner(n) == IF n[2] = "complete"
  // THEN "Launcher" ELSE "Main"). A completion report misrouted to Main is
  // rejected.
  if (msg.id == "complete" && msg.route == "Main") {
    return absl::InvalidArgumentError(
        "completion report must be delivered to Launcher, never Main");
  }

  // Delivery is only erased upon receiver acknowledgment (rule one message, one
  // ack).
  RETURN_IF_ERROR(transport.Deliver(msg));

  std::string path = MessagePath(id);
  RETURN_IF_ERROR(syscalls::unlink(path));

  if (journal_ != nullptr) {
    RETURN_IF_ERROR(journal_->Record({
        .action = "deliver",
        .run = 1,
        .role = msg.id,
        .recipient = msg.route,
    }));
  }
  return absl::OkStatus();
}

absl::Status Outbox::RedeliverAll(DeliveryTransport &transport) {
  ASSIGN_OR_RETURN(std::vector<std::string> pending, ListPending());
  absl::Status first_error;
  for (const std::string &id : pending) {
    absl::Status delivered = Deliver(id, transport);
    if (!delivered.ok() && first_error.ok()) {
      first_error = delivered;
    }
  }
  return first_error;
}

absl::StatusOr<std::vector<std::string>> Outbox::ListPending() const {
  ASSIGN_OR_RETURN(FileDescriptor dir,
                   syscalls::open(outbox_dir_, O_RDONLY | O_DIRECTORY));
  std::vector<std::string> pending;
  std::array<char, kGetdentsBufferSize> buf{};
  while (true) {
    ASSIGN_OR_RETURN(ssize_t n,
                     backing::Getdents64(dir, buf.data(), buf.size()));
    if (n == 0) break;
    for (ssize_t pos = 0; pos < n;) {
      const auto *entry =
          reinterpret_cast<const syscalls::linux_dirent64 *>(buf.data() + pos);
      pos += entry->d_reclen;
      std::string_view name(entry->d_name);
      if (absl::ConsumeSuffix(&name, ".json") && !name.starts_with('.')) {
        pending.emplace_back(name);
      }
    }
  }
  absl::c_sort(pending);
  return pending;
}

bool Outbox::IsPending(const std::string &id) const {
  std::string path = MessagePath(id);
  absl::StatusOr<struct stat> st = syscalls::stat(path);
  return st.ok();
}

absl::StatusOr<OutboxMessage> Outbox::Read(const std::string &id) const {
  std::string path = MessagePath(id);
  ASSIGN_OR_RETURN(std::string json, ReadFileContents(path));
  OutboxEntry entry;
  RETURN_IF_ERROR(google::protobuf::json::JsonStringToMessage(json, &entry));
  return OutboxMessage{
      .id = entry.id(),
      .route = entry.route(),
      .body = entry.body(),
  };
}

absl::Status Outbox::SendDeathNoticeToMain(std::string_view dead_foreman,
                                           DeliveryTransport &transport) {
  // Ruling 7.2: Main gets one notice that the foreman died, never the report.
  OutboxMessage notice = {
      .id = absl::StrCat("death:", dead_foreman),
      .route = "Main",
      .body = absl::StrCat("foreman ", dead_foreman, " exited unexpectedly"),
  };
  RETURN_IF_ERROR(Enqueue(notice));
  return Deliver(notice.id, transport);
}

}  // namespace dcfs::foreman
