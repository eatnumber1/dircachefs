// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/uml_time_travel_host.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/poll.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "test/qemu/combined_link.h"
#include "test/qemu/request_schedule.h"
#include "test/qemu/time_travel_controller.h"
#include "test/qemu/unix_time_travel_link.h"
#include "test/qemu/unix_vhost_user_link.h"
#include "test/qemu/vhost_user_blk.h"
#include "test/qemu/vhost_user_blk_io.h"

namespace dcfs {
namespace {

// One connection waits for accept, and no more is expected.
constexpr int kBacklog = 1;
// The runner's progress file (UmlTimeTravelHostOptions::progress_file).
constexpr std::size_t kProgressBytes = 2 * sizeof(std::uint64_t);

// What one disk's device needs for as long as the run.
struct HostDisk {
  std::unique_ptr<FileBlockStore> store;
  std::unique_ptr<UnixVhostUserLink> link;
  MappedGuestMemory memory;
};

// The guest's connection to the time-travel socket, or why there will be none.
absl::StatusOr<FileDescriptor> AcceptGuest(const FileDescriptor &listener,
                                           const FileDescriptor &abandon,
                                           const FileDescriptor *terminate) {
  constexpr std::int16_t kReady = POLLIN | POLLHUP | POLLERR;
  constexpr std::size_t kTerminateAt = 2;
  std::array<syscalls::PollEntry, kTerminateAt + 1> entries = {
      {{.fd = listener, .events = POLLIN},
       {.fd = abandon, .events = POLLIN},
       {.fd = terminate == nullptr ? absl::optional_ref<const FileDescriptor>()
                                   : *terminate,
        .events = POLLIN}}};
  RETURN_IF_ERROR(syscalls::poll(entries, absl::InfiniteDuration()).status());
  if ((entries[kTerminateAt].revents & kReady) != 0) {
    return absl::CancelledError("told to stop before the guest connected");
  }
  if ((entries[0].revents & kReady) == 0) {
    return absl::FailedPreconditionError(
        "the runner ended before the guest connected");
  }
  return Accept4(listener, 0);
}

// Writes `lines` to `report`, each after the program's name. Standard error
// is a file or a pipe, not a socket (WriteAll is for those). A report that
// cannot be written is lost: it is a hang guard's, and decides nothing.
void WriteText(const FileDescriptor &fd, std::string_view rest) {
  while (!rest.empty()) {
    absl::StatusOr<std::size_t> written =
        BackingWrite(fd, rest.data(), rest.size());
    if (!written.ok()) {
      written.status().IgnoreError();
      return;
    }
    rest.remove_prefix(*written);
  }
}

void WriteReport(const FileDescriptor *report,
                 const std::vector<std::string> &lines) {
  if (report == nullptr) return;
  std::string text;
  for (const std::string &line : lines) {
    absl::StrAppend(&text, "uml_time_travel_host: ", line, "\n");
  }
  WriteText(*report, text);
}

// A sink that writes each line to `fd` as it is made (a host that is killed
// has said what it had seen), `boot` after the event, or an empty one (no
// log) for null. Like the report, a log that cannot be written is lost.
RequestLogSink LineWriter(const FileDescriptor *fd, std::uint64_t boot) {
  if (fd == nullptr) return nullptr;
  return [fd, boot](std::string_view event, std::string_view fields) {
    WriteText(*fd, absl::StrCat(event, " boot=", boot, " ", fields, "\n"));
  };
}

// The report of a host told to stop (UmlTimeTravelHostOptions::report).
void ReportTerminated(const TimeTravelController &controller,
                      const std::vector<std::unique_ptr<VhostUserBlk>> &devices,
                      const RequestSchedule &schedule,
                      const FileDescriptor *report) {
  std::vector<std::string> lines = controller.trace().Lines();
  std::string summary =
      absl::StrCat("terminated: ", controller.DescribeState());
  for (std::size_t i = 0; i < devices.size(); ++i) {
    absl::StrAppend(&summary, "; disk ", i, ": ",
                    devices[i]->RequestsInFlight(), " requests in flight");
  }
  for (const std::string &rule : schedule.Unfinished()) {
    absl::StrAppend(&summary, "; ", rule);
  }
  lines.push_back(std::move(summary));
  WriteReport(report, lines);
}

// The cut's keep-set, disk by disk (FileBlockStore::Cut). A rule's disk
// is below the disk count (RequestSchedule::Parse was given it).
// FailedPrecondition for a kept write the guest never submitted.
absl::Status ApplyCut(const PowerCut &cut, const RequestSchedule &schedule,
                      std::vector<HostDisk> &disks) {
  std::vector<std::vector<CutKeep>> keeps(disks.size());
  for (const KeptWrite &kept : cut.keep) {
    std::optional<std::uint64_t> index = schedule.Resolve(kept.write);
    if (!index.has_value()) {
      return absl::FailedPreconditionError(absl::StrCat(
          kept.write.ToString(), " was never submitted before the cut"));
    }
    keeps[kept.write.disk].push_back({.request = *index,
                                      .name = kept.write.ToString(),
                                      .sectors = kept.sectors});
  }
  // Every disk's set is checked before any image is written, so a refused
  // set leaves all of them as they were.
  for (std::size_t i = 0; i < disks.size(); ++i) {
    RETURN_IF_ERROR(disks[i].store->CheckCut(keeps[i]));
  }
  for (std::size_t i = 0; i < disks.size(); ++i) {
    RETURN_IF_ERROR(disks[i].store->Cut(keeps[i]));
  }
  return absl::OkStatus();
}

// A run that `ended` (Run()'s status) other than by the cut. A cache (a run
// with a cut rule it did not reach) is written out to the images, with no
// fsync: a later process reads them through the same host page cache. With
// no cache there is nothing to write, as before there were cuts.
absl::StatusOr<UmlTimeTravelHostEnd> EndWithoutCut(
    absl::Status ended, const RequestSchedule &schedule,
    std::vector<HostDisk> &disks) {
  for (HostDisk &disk : disks) {
    RETURN_IF_ERROR(disk.store->WriteOut(disk.store->FlushPoint()));
  }
  std::vector<std::string> unfinished = schedule.Unfinished();
  if (absl::IsOutOfRange(ended)) {
    // Only a cut can be unfinished here: a held request is I/O in flight.
    if (!unfinished.empty()) {
      return absl::FailedPreconditionError(absl::StrCat(
          "the guest ended, but ", absl::StrJoin(unfinished, "; ")));
    }
    return UmlTimeTravelHostEnd::kGuestEnded;
  }
  // A guest that ended with a request held for a rule: say which rule.
  if (absl::IsDataLoss(ended) && !unfinished.empty()) {
    return absl::DataLossError(absl::StrCat(
        ended, "; rules that did not hold: ", absl::StrJoin(unfinished, "; ")));
  }
  return ended;
}

// Opens each disk's image into `disks`. Only a cut needs writes held off the
// image (`cut`); any other run writes through, as it did before there was a
// cut. A disk outside the schedule (after the first `scheduled_disks`) is
// never cut.
absl::Status OpenImages(const UmlTimeTravelHostOptions &options, bool cut,
                        std::size_t scheduled_disks,
                        std::vector<HostDisk> &disks) {
  for (std::size_t i = 0; i < disks.size(); ++i) {
    WriteCache cache =
        cut && i < scheduled_disks ? WriteCache::kVolatile : WriteCache::kNone;
    ASSIGN_OR_RETURN(FileDescriptor image,
                     syscalls::open(options.disks[i].image, O_RDWR));
    ASSIGN_OR_RETURN(disks[i].store,
                     FileBlockStore::Create(std::move(image), cache));
  }
  return absl::OkStatus();
}

// Has `controller` keep the runner's progress file (progress_file) up to
// date, as two words of a shared mapping that live as long as the process: each
// message costs the host two stores, and the runner reads what the last left.
absl::Status KeepProgressFile(const UmlTimeTravelHostOptions &options,
                              TimeTravelController *controller) {
  RETURN_IF_ERROR(WriteStringToFile(options.progress_file,
                                    std::string(kProgressBytes, '\0')));
  ASSIGN_OR_RETURN(FileDescriptor file,
                   syscalls::open(options.progress_file, O_RDWR, 0));
  ASSIGN_OR_RETURN(void *mapped,
                   syscalls::mmap(nullptr, kProgressBytes,
                                  PROT_READ | PROT_WRITE, MAP_SHARED, file, 0));
  std::span<std::uint64_t> words =
      SpanOf(static_cast<std::uint64_t *>(mapped), 2);
  controller->SetProgressHook(
      [words](std::uint64_t now, std::uint64_t messages) {
        __atomic_store_n(&words.front(), now, __ATOMIC_RELAXED);
        __atomic_store_n(&words[1], messages, __ATOMIC_RELAXED);
      });
  return absl::OkStatus();
}

}  // namespace

const FileDescriptor *UmlRequestLogFor(bool requested,
                                       const FileDescriptor &report) {
  return requested ? &report : nullptr;
}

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

absl::StatusOr<UmlTimeTravelHostEnd> RunUmlTimeTravelHost(
    const UmlTimeTravelHostOptions &options, const FileDescriptor &abandon,
    absl::FunctionRef<absl::Status()> ready) {
  if (options.disks.empty()) return absl::InvalidArgumentError("no disk");
  if (options.unscheduled_disks >= options.disks.size()) {
    return absl::InvalidArgumentError("every disk is outside the schedule");
  }
  std::size_t scheduled_disks =
      options.disks.size() - options.unscheduled_disks;
  // One schedule for every scheduled disk: a rule may name requests of two
  // of them. It outlives the devices, whose held requests call back into it.
  ASSIGN_OR_RETURN(RequestSchedule schedule,
                   RequestSchedule::Parse(options.schedule, scheduled_disks));
  std::vector<HostDisk> disks(options.disks.size());
  RETURN_IF_ERROR(
      OpenImages(options, schedule.cut().has_value(), scheduled_disks, disks));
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

  absl::StatusOr<FileDescriptor> accepted =
      AcceptGuest(time_travel_listener, abandon, options.terminate);
  if (absl::IsCancelled(accepted.status())) {
    WriteReport(options.report,
                {"terminated: waiting for the guest to connect"});
  }
  ASSIGN_OR_RETURN(FileDescriptor guest, std::move(accepted));
  ASSIGN_OR_RETURN(std::unique_ptr<UnixTimeTravelLink> time_travel,
                   UnixTimeTravelLink::Create(std::move(guest)));
  ASSIGN_OR_RETURN(std::unique_ptr<CombinedLink> link,
                   CombinedLink::Create(std::move(time_travel), links));
  CombinedLink *link_view = link.get();
  link_view->SetInterrupt(options.terminate);
  ASSIGN_OR_RETURN(
      std::unique_ptr<TimeTravelController> controller,
      TimeTravelController::Create(std::move(link), options.epoch_ns));
  // A progress file that cannot be kept leaves the runner with the CPU alone.
  if (!options.progress_file.empty()) {
    KeepProgressFile(options, controller.get()).IgnoreError();
  }
  RequestLogSink request_log =
      LineWriter(options.request_log, options.request_log_boot);
  // After the controller, which the devices' completions are queued on.
  std::vector<std::unique_ptr<VhostUserBlk>> devices;
  for (std::size_t i = 0; i < disks.size(); ++i) {
    ASSIGN_OR_RETURN(
        std::unique_ptr<VhostUserBlk> device,
        VhostUserBlk::Create(
            disks[i].link.get(), &disks[i].memory, disks[i].store.get(),
            controller.get(), options.latencies,
            i < scheduled_disks ? &schedule : nullptr, i, &request_log));
    RETURN_IF_ERROR(link_view->SetDevice(i, device.get()));
    devices.push_back(std::move(device));
  }
  // At the cut the writes in flight join the caches, which a cut may keep,
  // and the guest's time-travel link goes dead, so that it panics there.
  for (const std::unique_ptr<VhostUserBlk> &device : devices) {
    device->SetPowerCut([&devices, link_view]() -> absl::Status {
      for (const std::unique_ptr<VhostUserBlk> &each : devices) {
        RETURN_IF_ERROR(each->TakeWritesInFlight());
      }
      return link_view->PowerOff();
    });
  }

  // Run() never returns OK: the guest ends it by closing the socket, which
  // is the expected end only when nothing was left in flight (OutOfRange),
  // or after a cut by closing its device sockets as it exits (Aborted).
  absl::Status ended = controller->Run();
  if (absl::IsCancelled(ended)) {
    ReportTerminated(*controller, devices, schedule, options.report);
  }
  const std::optional<PowerCut> &cut = schedule.cut();
  if (cut.has_value() && schedule.cut_reached()) {
    // Only the guest's exit after the cut (Aborted: CombinedLink::Receive)
    // is the cut's end; anything else, SIGTERM included, is the run's
    // failure, and the report says it came after the cut.
    if (!absl::IsAborted(ended)) {
      WriteReport(options.report,
                  {absl::StrCat("power cut as scheduled: ", cut->text,
                                "; then the run failed: ", ended)});
      return ended;
    }
    // Each image gets what the cut kept.
    RETURN_IF_ERROR(ApplyCut(*cut, schedule, disks));
    WriteReport(options.report,
                {absl::StrCat("power cut as scheduled: ", cut->text)});
    return UmlTimeTravelHostEnd::kCut;
  }
  return EndWithoutCut(std::move(ended), schedule, disks);
}

}  // namespace dcfs
