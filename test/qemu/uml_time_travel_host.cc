// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/uml_time_travel_host.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/poll.h>

#include <array>
#include <cstdint>
#include <memory>
#include <utility>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/syscalls_extra.h"
#include "test/qemu/combined_link.h"
#include "test/qemu/time_travel_controller.h"
#include "test/qemu/unix_time_travel_link.h"
#include "test/qemu/unix_vhost_user_link.h"
#include "test/qemu/vhost_user_blk.h"
#include "test/qemu/vhost_user_blk_io.h"

namespace dcfs {
namespace {

// One connection waits for accept, and no more is expected.
constexpr int kBacklog = 1;

// The guest's connection to the time-travel socket, or why there will be none.
absl::StatusOr<FileDescriptor> AcceptGuest(const FileDescriptor &listener,
                                           const FileDescriptor &abandon) {
  constexpr std::int16_t kReady = POLLIN | POLLHUP | POLLERR;
  std::array<syscalls::PollEntry, 2> entries = {
      {{.fd = listener, .events = POLLIN}, {.fd = abandon, .events = POLLIN}}};
  RETURN_IF_ERROR(syscalls::poll(entries, absl::InfiniteDuration()).status());
  if ((entries[0].revents & kReady) == 0) {
    return absl::FailedPreconditionError(
        "the runner ended before the guest connected");
  }
  return Accept4(listener, 0);
}

}  // namespace

absl::Status RunUmlTimeTravelHost(const UmlTimeTravelHostOptions &options,
                                  const FileDescriptor &abandon,
                                  absl::FunctionRef<absl::Status()> ready) {
  ASSIGN_OR_RETURN(FileDescriptor image, syscalls::open(options.image, O_RDWR));
  ASSIGN_OR_RETURN(std::unique_ptr<FileBlockStore> store,
                   FileBlockStore::Create(std::move(image)));
  ASSIGN_OR_RETURN(FileDescriptor time_travel_listener,
                   ListenUnix(options.time_travel_socket, kBacklog));
  ASSIGN_OR_RETURN(FileDescriptor vhost_user_listener,
                   ListenUnix(options.vhost_user_socket, kBacklog));
  RETURN_IF_ERROR(ready());

  ASSIGN_OR_RETURN(FileDescriptor guest,
                   AcceptGuest(time_travel_listener, abandon));
  ASSIGN_OR_RETURN(std::unique_ptr<UnixTimeTravelLink> time_travel,
                   UnixTimeTravelLink::Create(std::move(guest)));
  ASSIGN_OR_RETURN(
      std::unique_ptr<UnixVhostUserLink> vhost_user,
      UnixVhostUserLink::CreateListening(std::move(vhost_user_listener)));
  ASSIGN_OR_RETURN(
      std::unique_ptr<CombinedLink> link,
      CombinedLink::Create(std::move(time_travel), {vhost_user.get()}));
  CombinedLink *link_view = link.get();
  ASSIGN_OR_RETURN(
      std::unique_ptr<TimeTravelController> controller,
      TimeTravelController::Create(std::move(link), options.epoch_ns));
  MappedGuestMemory memory;
  ASSIGN_OR_RETURN(std::unique_ptr<VhostUserBlk> device,
                   VhostUserBlk::Create(vhost_user.get(), &memory, store.get(),
                                        controller.get(), options.latencies));
  RETURN_IF_ERROR(link_view->SetDevice(0, device.get()));

  // Run() never returns OK: the guest ends it by closing the socket, which
  // is the expected end only when nothing was left in flight (OutOfRange).
  absl::Status ended = controller->Run();
  if (absl::IsOutOfRange(ended)) return absl::OkStatus();
  return ended;
}

}  // namespace dcfs
