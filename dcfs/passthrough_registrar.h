// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_PASSTHROUGH_REGISTRAR_H_
#define DCFS_PASSTHROUGH_REGISTRAR_H_

#include <atomic>
#include <optional>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"

namespace dcfs {

// Asks the kernel to serve the reads and writes of backing files itself (FUSE
// passthrough), and remembers what it has refused.
class PassthroughRegistrar {
 public:
  PassthroughRegistrar() = default;
  ~PassthroughRegistrar() = default;
  // Neither copied nor moved: a connection has one.
  PassthroughRegistrar(PassthroughRegistrar &&) = delete;
  PassthroughRegistrar &operator=(PassthroughRegistrar &&) = delete;
  PassthroughRegistrar(const PassthroughRegistrar &) = delete;
  PassthroughRegistrar &operator=(const PassthroughRegistrar &) = delete;

  // The FUSE device to register on; not owned, and it must outlive this and
  // every BackingId that Register gives.
  void set_device(const FileDescriptor &device) { device_ = &device; }
  // A failed RET_CHECK if there is no device, which main.cc rules out: it sets
  // one before the loop serves.
  absl::Status CheckDevice() const;

  // Asks the kernel to serve `fd`'s object's reads and writes itself
  // (FUSE_DEV_IOC_BACKING_OPEN on the device): its backing id, or none for dcfs
  // to serve them. Never an error: a refusal is a fallback. Needs the device:
  // its callers ask CheckDevice first.
  std::optional<BackingId> Register(const FileDescriptor &fd);

 private:
  // set_device's; null until then.
  const FileDescriptor *absl_nullable device_ = nullptr;
  // Set by the first registration the kernel refuses with EPERM: dcfs holds
  // CAP_SYS_ADMIN (main.cc refuses to start without it), so the connection
  // has passthrough off (fs/fuse/backing.c:fuse_backing_open, Linux
  // v7.3-rc7), for good. No registration is asked for after it.
  // Pinned: FusePassthroughFactsTest.ARegistrationWithoutTheGrantIsEperm
  std::atomic<bool> off_ = false;
  // Set by the first registration refused for its file alone (ELOOP, or
  // anything else), which logs, once: they recur per file.
  std::atomic<bool> told_file_refused_ = false;
};

}  // namespace dcfs

#endif  // DCFS_PASSTHROUGH_REGISTRAR_H_
