// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/uml_time_travel_host.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/poll.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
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

// What one disk's device needs for as long as the run.
struct HostDisk {
  std::unique_ptr<FileBlockStore> store;
  std::unique_ptr<UnixVhostUserLink> link;
  MappedGuestMemory memory;
};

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

absl::StatusOr<std::vector<UmlTimeTravelHostDisk>> PairUmlTimeTravelHostDisks(
    const std::vector<std::string> &sockets,
    const std::vector<std::string> &images) {
  if (sockets.empty() || sockets.size() != images.size()) {
    return absl::InvalidArgumentError(
        absl::StrCat(sockets.size(), " sockets and ", images.size(),
                     " images: want the same number, at least one"));
  }
  std::vector<UmlTimeTravelHostDisk> disks;
  disks.reserve(sockets.size());
  absl::flat_hash_set<std::string> seen;
  for (std::size_t i = 0; i < sockets.size(); ++i) {
    for (const std::string &path : {sockets[i], images[i]}) {
      if (path.empty()) {
        return absl::InvalidArgumentError(
            absl::StrCat("disk ", i, " has an empty path"));
      }
      if (!seen.insert(path).second) {
        return absl::InvalidArgumentError(
            absl::StrCat(path, " is named twice"));
      }
    }
    disks.push_back({.vhost_user_socket = sockets[i], .image = images[i]});
  }
  return disks;
}

absl::Status RunUmlTimeTravelHost(const UmlTimeTravelHostOptions &options,
                                  const FileDescriptor &abandon,
                                  absl::FunctionRef<absl::Status()> ready) {
  if (options.disks.empty()) return absl::InvalidArgumentError("no disk");
  std::vector<HostDisk> disks(options.disks.size());
  for (std::size_t i = 0; i < disks.size(); ++i) {
    ASSIGN_OR_RETURN(FileDescriptor image,
                     syscalls::open(options.disks[i].image, O_RDWR));
    ASSIGN_OR_RETURN(disks[i].store, FileBlockStore::Create(std::move(image)));
  }
  ASSIGN_OR_RETURN(FileDescriptor time_travel_listener,
                   ListenUnix(options.time_travel_socket, kBacklog));
  std::vector<UnixVhostUserLink *> links;
  for (std::size_t i = 0; i < disks.size(); ++i) {
    ASSIGN_OR_RETURN(FileDescriptor listener,
                     ListenUnix(options.disks[i].vhost_user_socket, kBacklog));
    ASSIGN_OR_RETURN(disks[i].link,
                     UnixVhostUserLink::CreateListening(std::move(listener)));
    links.push_back(disks[i].link.get());
  }
  RETURN_IF_ERROR(ready());

  ASSIGN_OR_RETURN(FileDescriptor guest,
                   AcceptGuest(time_travel_listener, abandon));
  ASSIGN_OR_RETURN(std::unique_ptr<UnixTimeTravelLink> time_travel,
                   UnixTimeTravelLink::Create(std::move(guest)));
  ASSIGN_OR_RETURN(std::unique_ptr<CombinedLink> link,
                   CombinedLink::Create(std::move(time_travel), links));
  CombinedLink *link_view = link.get();
  ASSIGN_OR_RETURN(
      std::unique_ptr<TimeTravelController> controller,
      TimeTravelController::Create(std::move(link), options.epoch_ns));
  // After the controller, which the devices' completions are queued on.
  std::vector<std::unique_ptr<VhostUserBlk>> devices;
  for (std::size_t i = 0; i < disks.size(); ++i) {
    ASSIGN_OR_RETURN(std::unique_ptr<VhostUserBlk> device,
                     VhostUserBlk::Create(disks[i].link.get(), &disks[i].memory,
                                          disks[i].store.get(),
                                          controller.get(), options.latencies));
    RETURN_IF_ERROR(link_view->SetDevice(i, device.get()));
    devices.push_back(std::move(device));
  }

  // Run() never returns OK: the guest ends it by closing the socket, which
  // is the expected end only when nothing was left in flight (OutOfRange).
  absl::Status ended = controller->Run();
  if (absl::IsOutOfRange(ended)) return absl::OkStatus();
  return ended;
}

}  // namespace dcfs
