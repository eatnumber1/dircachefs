// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_SYSLOG_RECEIVER_H_
#define TEST_QEMU_GUEST_SYSLOG_RECEIVER_H_

#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

// Stands in for the machine's logger: a thread receives what daemons send to
// the socket, so that a test can read what they logged.
class SyslogReceiver {
 public:
  // Receives at `path` ("/dev/log"), which must not exist.
  static absl::StatusOr<std::unique_ptr<SyslogReceiver>> Start(
      std::string_view path);
  SyslogReceiver(const SyslogReceiver &) = delete;
  SyslogReceiver &operator=(const SyslogReceiver &) = delete;
  SyslogReceiver(SyslogReceiver &&) = delete;
  SyslogReceiver &operator=(SyslogReceiver &&) = delete;
  // Ends the thread if Finish has not.
  ~SyslogReceiver();

  // Returns every message sent before the call, in the order sent, and ends the
  // socket: a later send fails with EPIPE. A last message to the path shows
  // that a daemon's would have arrived, as an empty log says that nothing was
  // logged: an error if it cannot be sent. To be called once.
  absl::StatusOr<std::vector<std::string>> Finish();

 private:
  SyslogReceiver(FileDescriptor socket, std::string_view path)
      : socket_(std::move(socket)), path_(path) {}
  // Sends the last message, as a daemon sends its own.
  absl::Status SendEnd() const;
  // The thread: receives until the last message, or until the log is given up.
  absl::Status Receive();

  FileDescriptor socket_;
  std::string path_;
  // Set before the socket ends without a last message.
  std::atomic<bool> given_up_ = false;
  // The thread's own until it is joined.
  std::vector<std::string> messages_;
  absl::Status received_;
  std::thread thread_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_SYSLOG_RECEIVER_H_
