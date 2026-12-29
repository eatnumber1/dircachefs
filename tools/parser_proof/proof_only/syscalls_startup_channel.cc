// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs/startup_channel.cc for its proofs
// (harness_startup_channel.cc): the calls of both halves of the fork, the
// report's bytes and words, and the texts of lines. Each stub gives any answer
// that its call may give, failures included, and checks what it is asked for.
#include <fcntl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "dcfs/mount_dcfs.h"
#include "tools/parser_proof/added_text.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"
#include "tools/parser_proof/startup_channel_ghost.h"

namespace dcfs {

StartupGhost g_startup;

FileDescriptor Numbered(int number) {
  FileDescriptor fd;
  *reinterpret_cast<int *>(&fd) = number;
  return fd;
}
int NumberOf(const FileDescriptor &fd) {
  return *reinterpret_cast<const int *>(&fd);
}

void NoteAdded(std::string_view text) {
  if (g_startup.texts_added >= kMostTexts) return;
  g_startup.added[g_startup.texts_added++] = text.front();
}

namespace {

char AnyByte(const void *absl_nonnull name) {
  return static_cast<char>(Any32(name));
}

// OK or a failure, which is kept in `told`.
absl::Status Any(const void *absl_nonnull name, uintptr_t &told) {
  if (!Either(name)) return absl::OkStatus();
  absl::Status failed = AnyErrno();
  told = Inlined(failed);
  return failed;
}

bool IsOpen(const FileDescriptor &fd, int number) {
  return NumberOf(fd) == number &&
         g_startup.closed_at[static_cast<size_t>(number)] == 0;
}

// The next bytes to send are any that begin with `first`.
std::string AnyBytes(char first) {
  g_startup.bytes = {first, AnyByte("second"), AnyByte("third")};
  g_startup.sent = 0;
  ++g_startup.encoded;
  std::string bytes;
#pragma clang loop unroll(disable)
  for (char byte : g_startup.bytes) bytes.push_back(byte);
  return bytes;
}

// A step of the daemon's away from the wrapper: none comes after one that
// failed.
absl::Status Leaves(const void *absl_nonnull name) {
  Check(g_startup.attached_still == 0, "goes-on-though-attached");
  return Any(name, g_startup.attached_still);
}

}  // namespace

// What dcfs says of a status, in one byte, and the exit status that it gives.
// NOLINTBEGIN(misc-use-internal-linkage,modernize-use-string-view): the linker
// resolves this name, as the symbol it overrides.
std::string InWords(uintptr_t rep, absl::StatusToStringMode mode) __asm__(
    "_ZN4absl12lts_202608176Status12ToStringSlowEmNS0_18StatusToStringModeE");
std::string InWords(uintptr_t rep, absl::StatusToStringMode) {
  g_startup.in_words = rep;
  g_startup.words = AnyByte("words");
  return {g_startup.words};
}
// NOLINTEND(misc-use-internal-linkage,modernize-use-string-view)
int ExitStatusFor(const absl::Status &status) {
  g_startup.exit_status_of = Inlined(status);
  g_startup.exit_status_told = static_cast<int>(Any32("exit-status"));
  return g_startup.exit_status_told;
}

std::string EncodeStartupReport(const StartupReport &report) {
  g_startup.ready = report.ready;
  g_startup.exit_status = report.exit_status;
  g_startup.message_size = report.message.size();
  g_startup.message = report.message.empty() ? '\0' : report.message.front();
  return AnyBytes(kEncodedReport);
}
std::string EncodeStartupWarning(std::string_view warning) {
  Check(warning.size() == 1, "another-warning");
  g_startup.warning = warning.front();
  return AnyBytes(kEncodedWarning);
}
StartupReport DecodeStartupReport(std::string_view bytes) {
  ++g_startup.decoded;
  Check(bytes.size() == g_startup.received_size, "not-all-read");
  int differ = 0;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t at = 0; at < bytes.size(); ++at) {
    differ |= bytes[at] ^ g_startup.received[at];
  }
  Check(differ == 0, "not-as-received");
  StartupReport report;
  report.ready = Either("told-ready");
  report.unreported = !report.ready && Either("told-nothing");
  report.exit_status = static_cast<int>(Any32("told-status"));
  g_startup.message = AnyByte("told-message");
  report.message = {g_startup.message};
  if (Either("told-a-warning")) {
    g_startup.warning = AnyByte("told-warning");
    report.warnings.push_back({g_startup.warning});
  }
  g_startup.told_ready = report.ready;
  g_startup.told_nothing = report.unreported;
  g_startup.told_status = report.exit_status;
  g_startup.warnings = report.warnings.size();
  return report;
}

// The texts of lines.

// The linker resolves these names, as the symbols they override.
// NOLINTBEGIN(misc-use-internal-linkage)

// The characters of a number.
using Digits = signed char;
Digits *absl_nonnull
NumberText(int number, Digits *absl_nonnull buffer) __asm__(
    "_ZN4absl12lts_2026081716numbers_internal15FastIntToBufferEiPc");
Digits *absl_nonnull NumberText(int number, Digits *absl_nonnull buffer) {
  g_startup.number_made = number;
  return buffer;
}
std::string Joined(const absl::AlphaNum &, const absl::AlphaNum &) __asm__(
    "_ZN4absl12lts_202608176StrCatERKNS0_8AlphaNumES3_");
std::string Joined(const absl::AlphaNum &first, const absl::AlphaNum &) {
  // "killed by signal ", or "exit status ".
  return {first.Piece().front() == 'k' ? kKilled : kExited};
}
void *absl_nonnull
SaidText(void *absl_nonnull message, const std::string &) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsERKNSt3__"
    "112basic_stringIcNS3_11char_traitsIcEENS3_9allocatorIcEEEE");
void *absl_nonnull SaidText(void *absl_nonnull message,
                            const std::string &text) {
  if (text.empty() || g_startup.texts_said >= kMostTexts) return message;
  g_startup.texts[g_startup.texts_said++] = text.front();
  g_startup.number_said = g_startup.number_made;
  return message;
}

// (log_ghost_stubs.cc has the wider number's.)
void *absl_nonnull
Number64(void *absl_nonnull message, const int64_t &number) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsIlEERS2_RKT_");
void *absl_nonnull
Number32(void *absl_nonnull message, const int32_t &number) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsIiEERS2_RKT_");
void *absl_nonnull Number32(void *absl_nonnull message, const int32_t &number) {
  return Number64(message, number);
}

// A descriptor closes once, whatever close(2) answers.
absl::Status CloseNumbered(int *absl_nonnull fd) __asm__(
    "_ZN7bedrock8syscalls5closeEONS_14FileDescriptorE");
absl::Status CloseNumbered(int *absl_nonnull fd) {
  auto number = static_cast<size_t>(*fd);
  *fd = -1;
  Check(number < kDescriptors && g_startup.closed_at[number] == 0,
        "closed-twice");
  g_startup.closed_at[number] = ++g_startup.events;
  return Any("close", g_startup.unclosed[number]);
}

[[noreturn]] void Exit(int) __asm__("_ZN7bedrock8syscalls5_exitEi");
void Exit(int status) {
  AtExit(status);
  Assume(false);
  __builtin_unreachable();
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs

namespace bedrock {

absl::StatusOr<FileDescriptor> BackingOpenat(DirFd dir, std::string_view path,
                                             int flags, mode_t) {
  dcfs::Check(
      dir.descriptor() == nullptr && path == "/dev/null" && flags == O_RDWR,
      "opens-another");
  if (absl::Status failed = dcfs::Leaves("open"); !failed.ok()) return failed;
  return dcfs::Numbered(dcfs::kNull);
}

namespace syscalls {

absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> socketpair(
    int domain, int type, int protocol) {
  dcfs::Check(domain == AF_UNIX && type == SOCK_STREAM && protocol == 0,
              "another-channel");
  if (absl::Status failed = dcfs::Any("socketpair", dcfs::g_startup.no_channel);
      !failed.ok()) {
    return failed;
  }
  return std::pair(dcfs::Numbered(dcfs::kParentEnd),
                   dcfs::Numbered(dcfs::kChildEnd));
}
absl::StatusOr<pid_t> fork() {
  if (absl::Status failed = dcfs::Any("fork", dcfs::g_startup.no_fork);
      !failed.ok()) {
    return failed;
  }
  return dcfs::g_startup.child;
}

// A stream socket takes some of the bytes, or none and an errno. (With no more
// than kEncodedSize bytes there are no more sends than that.)
absl::StatusOr<size_t> sendmsg(const FileDescriptor &socket,
                               std::span<const std::byte> data,
                               std::span<const FileDescriptor *const> fds) {
  dcfs::StartupGhost &ghost = dcfs::g_startup;
  dcfs::Check(dcfs::IsOpen(socket, dcfs::kChildEnd), "sent-elsewhere");
  dcfs::Check(ghost.unsent == 0, "sent-after-a-failure");
  size_t rest = dcfs::kEncodedSize - ghost.sent;
  dcfs::Check(rest > 0 && data.size() == rest, "not-the-rest");
  int differ = 0;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t at = ghost.sent; at < dcfs::kEncodedSize; ++at) {
    differ |= static_cast<char>(data[at - ghost.sent]) ^ ghost.bytes[at];
  }
  dcfs::Check(differ == 0, "other-bytes");
  ++ghost.sends;
  ghost.sent_at = ++ghost.events;
  if (absl::Status failed = dcfs::Any("send", ghost.unsent); !failed.ok()) {
    return failed;
  }
  if (!fds.empty()) {
    dcfs::Check(fds.size() == 1 && !ghost.mount_sent && ghost.sent == 0 &&
                    dcfs::IsOpen(*fds.front(), dcfs::kMount),
                "another-descriptor-sent");
    ghost.mount_sent = true;
  }
  size_t taken = dcfs::Any64("taken");
  dcfs::Assume(taken > 0 && taken <= rest);
  ghost.sent += taken;
  dcfs::Assume(ghost.sends <= dcfs::kEncodedSize);
  return taken;
}
absl::StatusOr<ReceivedMessage> recvmsg(const FileDescriptor &socket,
                                        std::span<std::byte> buffer,
                                        size_t max_fds) {
  dcfs::StartupGhost &ghost = dcfs::g_startup;
  dcfs::Check(dcfs::IsOpen(socket, dcfs::kParentEnd), "read-elsewhere");
  // It would never come to an end.
  dcfs::Check(ghost.closed_at[dcfs::kChildEnd] != 0, "waits-for-itself");
  dcfs::Check(ghost.unread == 0, "read-after-a-failure");
  dcfs::Check(max_fds == 1 && buffer.size() >= 2, "no-room");
  if (absl::Status failed = dcfs::Any("receive", ghost.unread); !failed.ok()) {
    return failed;
  }
  ReceivedMessage message;
  if (ghost.receives == dcfs::kMostMessages || dcfs::Either("its-end")) {
    return message;
  }
  ++ghost.receives;
  message.size = dcfs::Either("two-bytes") ? 2 : 1;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t at = 0; at < message.size; ++at) {
    char byte = dcfs::AnyByte("received");
    buffer[at] = static_cast<std::byte>(byte);
    ghost.received[ghost.received_size++] = byte;
  }
  if (!ghost.mount_received && dcfs::Either("with-the-mount")) {
    ghost.mount_received = true;
    message.fds.push_back(dcfs::Numbered(dcfs::kMount));
  }
  return message;
}

absl::StatusOr<pid_t> setsid() {
  if (absl::Status failed = dcfs::Leaves("setsid"); !failed.ok()) return failed;
  dcfs::g_startup.new_session = true;
  return 1;
}
absl::Status chdir(std::string_view path) {
  dcfs::Check(path == "/", "holds-a-directory");
  absl::Status answer = dcfs::Leaves("chdir");
  dcfs::g_startup.at_the_root = answer.ok();
  return answer;
}
absl::Status dup2(const FileDescriptor &oldfd, int newfd) {
  dcfs::Check(dcfs::IsOpen(oldfd, dcfs::kNull), "not-the-null-device");
  auto number = static_cast<size_t>(newfd);
  dcfs::Check(number < dcfs::kStandardFiles, "another-descriptor-replaced");
  absl::Status answer = dcfs::Leaves("dup2");
  dcfs::g_startup.nulled[number] = answer.ok();
  return answer;
}

absl::Status move_mount(DirFd from, std::string_view from_path, DirFd to,
                        std::string_view to_path, unsigned int flags) {
  dcfs::StartupGhost &ghost = dcfs::g_startup;
  ++ghost.attaches;
  dcfs::Check(from_path.empty() && to_path.empty() &&
                  flags == (MOVE_MOUNT_F_EMPTY_PATH | MOVE_MOUNT_T_EMPTY_PATH),
              "attached-otherwise");
  dcfs::Check(to.descriptor() != nullptr &&
                  dcfs::IsOpen(*to.descriptor(), dcfs::kMountPoint),
              "attached-elsewhere");
  dcfs::Check(from.descriptor() != nullptr, "another-mount-attached");
  int number = dcfs::NumberOf(*from.descriptor());
  dcfs::Check(number == (ghost.mount_received ? dcfs::kMount : -1),
              "another-mount-attached");
  // (None came.)
  if (number == -1) {
    absl::Status none = ErrnoToStatus(EBADF, "");
    ghost.unattached = dcfs::Inlined(none);
    return none;
  }
  return dcfs::Any("attach", ghost.unattached);
}
absl::StatusOr<pid_t> waitpid(pid_t pid, int *absl_nullable status,
                              int options) {
  dcfs::StartupGhost &ghost = dcfs::g_startup;
  dcfs::Check(pid == ghost.child && options == 0 && status != nullptr,
              "waits-for-another");
  ++ghost.waits;
  ghost.waited_at = ++ghost.events;
  if (absl::Status failed = dcfs::Any("wait", ghost.unwaited); !failed.ok()) {
    return failed;
  }
  ghost.wait_status = static_cast<int>(dcfs::Any32("wait-status"));
  *status = ghost.wait_status;
  return pid;
}

}  // namespace syscalls
}  // namespace bedrock
