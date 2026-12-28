// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The registration of a backing file for passthrough (dcfs/backing.cc:
// BackingId, as it is), for crux-llvm, over the stub of ioctl(2)
// (backing_id_stubs.cc) and that of the log.
//
// Proved, for any answers of the kernel:
// - Register asks once, on the device, for the file that it was given, and
//   tells the kernel's id, or its errno, and then nothing is closed;
// - the id is closed once, on the device, when its owner ends, however often it
//   was moved before, and not earlier;
// - an id that cannot be closed is a line at ERROR, with the id and the error;
//   nothing else is logged at WARNING or above.
//
// Not covered: who owns an id and for how long (the proofs of an open and of a
// release have that each is ended with the last open of its file).

#include <array>
#include <cstdint>
#include <optional>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "tools/parser_proof/backing_id_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/log_ghost.h"

namespace dcfs {
namespace {

enum class Line : uint8_t { kNotClosed };
constexpr auto kLines = std::to_array<NamedLine>({
    {.level = LogLevel::kError, .begins = "closing passthrough backing id "},
});

// A descriptor of the number; it is never closed.
union Descriptor {
  explicit Descriptor(int fd) : number(fd) {}
  Descriptor(const Descriptor &) = delete;
  Descriptor &operator=(const Descriptor &) = delete;
  Descriptor(Descriptor &&) = delete;
  Descriptor &operator=(Descriptor &&) = delete;
  ~Descriptor() {}
  int number;
  FileDescriptor value;
};

// The errno of a failure that the stubs keep.
int ErrnoOf(uintptr_t failed) {
  return StatusToErrno(*reinterpret_cast<const absl::Status *>(&failed));
}

void ProveRegistered(absl::StatusOr<BackingId> registered) {
  Check(registered->value() == g_backing_id.id, "another-id");
  std::optional<BackingId> kept(*std::move(registered));
  registered = absl::CancelledError();
  Check(g_backing_id.closes == 0, "closed-too-early");
  Check(kept->value() == g_backing_id.id, "another-id");
  kept.reset();
  Check(g_backing_id.closes == 1, "closed-once");
  const WrittenLine &line = LineOf(Line::kNotClosed);
  Check(line.times == (g_backing_id.failed != 0 ? 1 : 0), "failure-not-said");
  Check(line.times == 0 || (line.number == g_backing_id.id &&
                            line.status == g_backing_id.failed),
        "line-of-another");
#ifdef VACUITY_ACCEPT
  if (g_backing_id.failed == 0) Check(false, "vacuity-accept");
#endif
}

void Prove() {
  g_log = {.named = kLines};
  Descriptor device(kDeviceFd);
  Descriptor backing(kBackingFd);
  absl::StatusOr<BackingId> registered =
      BackingId::Register(device.value, backing.value);
  Check(g_backing_id.opens == 1, "asked-once");
  Check(registered.ok() == (g_backing_id.failed == 0), "answer");
  if (registered.ok()) {
    ProveRegistered(std::move(registered));
  } else {
    Check(StatusToErrno(registered.status()) == ErrnoOf(g_backing_id.failed),
          "another-errno");
    Check(g_backing_id.closes == 0, "closed-too-early");
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
  }
  Check(g_log.others == 0, "another-line");
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
