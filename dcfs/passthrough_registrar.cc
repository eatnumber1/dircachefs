// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/passthrough_registrar.h"

#include <atomic>
#include <cerrno>
#include <optional>
#include <utility>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"

namespace dcfs {

absl::Status PassthroughRegistrar::CheckDevice() const {
  // Invariant: main.cc gives the device (DirCacheFS::set_device) before
  // the loop serves the first request, and only a request registers a
  // backing file.
  RET_CHECK(device_ != nullptr)
      << "no FUSE device to register backing files on";
  return absl::OkStatus();
}

std::optional<BackingId> PassthroughRegistrar::Register(
    const FileDescriptor &fd) {
  // device_ is set: each caller's CheckDevice.
  if (off_.load(std::memory_order_relaxed)) return std::nullopt;
  absl::StatusOr<BackingId> id = BackingId::Register(*device_, fd);
  if (id.ok()) return *std::move(id);
  // Not libfuse's fuse_passthrough_open, which logs every refusal at ERR:
  // EPERM is the connection's (passthrough off), the rest the file's.
  int err = CarriedErrno(id.status());
  if (err == EPERM) {
    off_.store(true, std::memory_order_relaxed);
    LOG(INFO) << "the kernel left FUSE passthrough off for this connection ("
              << id.status() << "); dcfs serves every file's I/O itself";
  } else if (!told_file_refused_.exchange(true, std::memory_order_relaxed)) {
    LOG(INFO) << "the kernel refused passthrough for a backing file"
              << (err == ELOOP ? " stacked too deep" : "") << " ("
              << id.status()
              << "); dcfs serves such files' I/O itself, and says so once";
  }
  return std::nullopt;
}

}  // namespace dcfs
