// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_QEMU_MONITOR_H_
#define TEST_QEMU_QEMU_MONITOR_H_

// QEMU's own view of a hung guest's virtio-blk disks, asked of its HMP monitor
// with the sysrq dump (sysrq_dump.h). The guest's dump says what the guest
// waits for; this says whether QEMU has the request: last_avail_idx is how
// far QEMU has taken the guest's requests, used_idx how far it has completed
// them. The monitor is a socket pressure_probe --sysrq-at gives QEMU as the
// descriptor kMonitorFd (run-qemu.sh: -chardev socket,fd=3 -mon), as a path
// in the run's directory could pass a socket's 107 bytes.
// The commands (hw/virtio/virtio-hmp-cmds.c, QEMU 10.0): info virtio, info
// virtio-queue-status PATH N, info virtio-queue-element PATH N, info block
// and info blockstats.
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

// The descriptor number QEMU's monitor is on.
inline constexpr int kMonitorFd = 3;

// What begins each line this prints into the log.
inline constexpr std::string_view kStatePrefix = "QEMU-STATE";

// A device `info virtio` lists: its QOM path and its name ("virtio-blk").
struct VirtioDevice {
  std::string path;
  std::string name;
};

// What an HMP command printed, from the bytes the monitor sent for it: its
// readline echoes the command as it takes it (cursor keys and all), which
// ends at the first CR LF; and the prompt, "(qemu) ", ends the reply. The
// carriage returns are gone from what is returned.
std::string HmpOutput(std::string_view reply);

// The devices `output` (of `info virtio`) lists, in its order.
std::vector<VirtioDevice> ParseVirtioDevices(std::string_view output);

// The line for queue `queue` of `path` from the output of `info
// virtio-queue-status`: the five indexes asked for and, from the first two,
// how many requests QEMU has taken and not completed. An error the monitor
// printed ("Error: ...") is the line's text, not indexes.
std::string FormatQueueStatus(std::string_view path, int queue,
                              std::string_view output);

// What `fd` (a socket or a pipe) has to read, at most a buffer's worth (the
// thin read has a Backing twin for the files of dcfs's backing filesystem).
// 0 bytes is its end.
absl::StatusOr<std::string> ReadAvailable(const FileDescriptor &fd);

// `output` a line each, `what` and a colon after kStatePrefix.
std::string PrefixLines(std::string_view what, std::string_view output);

// Asks the monitor on `monitor` (a connected stream socket) for the state of
// every virtio-blk device and appends it to `text` as the lines to print,
// each after kStatePrefix, as it comes: what was gathered is there whatever
// follows. Each command waits for the monitor's reply to the one before (its
// prompt). The first wait is for the banner QEMU's monitor prints when its
// chardev opens (monitor_event, CHR_EVENT_OPENED in monitor/hmp.c, as at the
// start of every one of this program's connections: the socket is open from
// the start). A monitor that closes, which is QEMU ending, is no error: its
// line is appended and the status is OK.
absl::Status QueryQemuState(const FileDescriptor &monitor, std::string &text);

}  // namespace dcfs

#endif  // TEST_QEMU_QEMU_MONITOR_H_
