// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/nfs_booted_client.h"

#include <netinet/in.h>
#include <sys/socket.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "bedrock/fd.h"
#include "bedrock/ret_check.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/files.h"

namespace dcfs {
namespace {

constexpr uint16_t kNfsPort = 2049;

// XDR (RFC 4506): big-endian words, and bytes padded to one.
constexpr size_t kWord = 4;
constexpr int kBitsOfAByte = 8;
constexpr uint32_t kByteMask = 0xff;

void PutWord(std::string &out, uint32_t value) {
  for (int byte = kWord - 1; byte >= 0; --byte) {
    out.push_back(
        static_cast<char>((value >> (byte * kBitsOfAByte)) & kByteMask));
  }
}

void PutBytes(std::string &out, std::string_view bytes) {
  PutWord(out, static_cast<uint32_t>(bytes.size()));
  out.append(bytes);
  out.append((kWord - (bytes.size() % kWord)) % kWord, '\0');
}

// Takes the words of an answer one by one.
class Answer {
 public:
  explicit Answer(std::string bytes) : bytes_(std::move(bytes)) {}

  absl::StatusOr<uint32_t> Word() {
    RET_CHECK_LE(at_ + kWord, bytes_.size()) << "a short answer";
    uint32_t value = 0;
    for (size_t i = 0; i < kWord; ++i) {
      value = (value << kBitsOfAByte) | static_cast<unsigned char>(bytes_[at_]);
      ++at_;
    }
    return value;
  }

 private:
  std::string bytes_;
  size_t at_ = 0;
};

// A remote procedure call (RFC 5531) as root by AUTH_SYS, as the kernel's
// client makes these two, of a COMPOUND (RFC 8881 section 16.2) of the one
// operation `op` with `args`.
std::string Compound(uint32_t op, std::string_view args) {
  constexpr uint32_t kXid = 1;
  constexpr uint32_t kCall = 0;
  constexpr uint32_t kRpcVersion = 2;
  constexpr uint32_t kNfsProgram = 100003;
  constexpr uint32_t kNfsVersion = 4;
  constexpr uint32_t kCompoundProcedure = 1;
  constexpr uint32_t kAuthSys = 1;
  constexpr uint32_t kMinorVersion = 2;

  std::string credentials;
  PutWord(credentials, 0);  // the stamp
  PutBytes(credentials, "booted");
  PutWord(credentials, 0);  // uid
  PutWord(credentials, 0);  // gid
  PutWord(credentials, 0);  // no other groups

  std::string call;
  for (uint32_t word : {kXid, kCall, kRpcVersion, kNfsProgram, kNfsVersion,
                        kCompoundProcedure, kAuthSys}) {
    PutWord(call, word);
  }
  PutBytes(call, credentials);
  PutWord(call, 0);  // the verifier: AUTH_NONE
  PutBytes(call, "");
  PutBytes(call, "");  // the tag
  PutWord(call, kMinorVersion);
  PutWord(call, 1);  // operations
  PutWord(call, op);
  call.append(args);
  return call;
}

absl::StatusOr<std::string> ReadExactly(const FileDescriptor &socket,
                                        size_t size) {
  std::string bytes(size, '\0');
  std::span<char> rest(bytes);
  while (!rest.empty()) {
    ASSIGN_OR_RETURN(
        syscalls::ReceivedMessage part,
        syscalls::recvmsg(socket, std::as_writable_bytes(rest), 0));
    RET_CHECK_GT(part.size, 0u) << "the server closed the connection";
    rest = rest.subspan(part.size);
  }
  return bytes;
}

// Sends the call and returns its answer from the operation's status on.
absl::StatusOr<Answer> Ask(const FileDescriptor &socket, uint32_t op,
                           std::string_view args) {
  // RFC 5531 section 11: a record is one fragment here, the last.
  constexpr uint32_t kLastFragment = 0x80000000;
  std::string call = Compound(op, args);
  std::string record;
  PutWord(record, kLastFragment | static_cast<uint32_t>(call.size()));
  record.append(call);
  ASSIGN_OR_RETURN(size_t sent,
                   syscalls::send(socket, record.data(), record.size(), 0));
  RET_CHECK_EQ(sent, record.size());

  ASSIGN_OR_RETURN(std::string marker, ReadExactly(socket, kWord));
  ASSIGN_OR_RETURN(uint32_t length, Answer(std::move(marker)).Word());
  RET_CHECK_NE(length & kLastFragment, 0u);
  ASSIGN_OR_RETURN(std::string bytes,
                   ReadExactly(socket, length & ~kLastFragment));
  Answer answer(std::move(bytes));
  // The call's number, REPLY, MSG_ACCEPTED, the verifier's flavour and length,
  // SUCCESS.
  for (uint32_t want : {1u, 1u, 0u, 0u, 0u, 0u}) {
    ASSIGN_OR_RETURN(uint32_t word, answer.Word());
    RET_CHECK_EQ(word, want) << "the server did not take the call";
  }
  // The COMPOUND's status, which is its last operation's, and its tag.
  RETURN_IF_ERROR(answer.Word().status());
  ASSIGN_OR_RETURN(uint32_t tag, answer.Word());
  RET_CHECK_EQ(tag, 0u);
  ASSIGN_OR_RETURN(uint32_t operations, answer.Word());
  RET_CHECK_EQ(operations, 1u);
  ASSIGN_OR_RETURN(uint32_t answered, answer.Word());
  RET_CHECK_EQ(answered, op);
  return answer;
}

// channel_attrs4 (RFC 8881 section 18.36.1): one slot, of small calls.
void PutChannel(std::string &out) {
  constexpr uint32_t kPadding = 0;
  constexpr uint32_t kLargestCall = 4096;
  constexpr uint32_t kLargestCached = 1024;
  constexpr uint32_t kOperations = 8;
  constexpr uint32_t kSlots = 1;
  constexpr uint32_t kNoRdma = 0;
  for (uint32_t word : {kPadding, kLargestCall, kLargestCall, kLargestCached,
                        kOperations, kSlots, kNoRdma}) {
    PutWord(out, word);
  }
}

}  // namespace

absl::StatusOr<uint32_t> CreateSessionAfterABoot() {
  constexpr uint32_t kExchangeId = 42;
  constexpr uint32_t kCreateSession = 43;

  ASSIGN_OR_RETURN(FileDescriptor socket,
                   syscalls::socket(AF_INET, SOCK_STREAM, 0));
  sockaddr_in server = {};
  server.sin_family = AF_INET;
  server.sin_port = htons(kNfsPort);
  server.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  RETURN_IF_ERROR(syscalls::connect(
      socket, reinterpret_cast<const sockaddr &>(server), sizeof server));

  ASSIGN_OR_RETURN(std::string host,
                   ReadFileToString("/proc/sys/kernel/hostname"));
  std::string exchange;
  // The verifier, which the kernel's client makes of the time of its boot.
  exchange.append("booted\0\0", 2 * kWord);
  PutBytes(exchange,
           absl::StrCat("Linux NFSv4.2 ", absl::StripAsciiWhitespace(host)));
  PutWord(exchange, 0);  // flags
  PutWord(exchange, 0);  // SP4_NONE
  PutWord(exchange, 0);  // no word of the implementation
  ASSIGN_OR_RETURN(Answer client, Ask(socket, kExchangeId, exchange));
  ASSIGN_OR_RETURN(uint32_t exchanged, client.Word());
  if (exchanged != 0) return exchanged;

  std::string create;
  // The client's number, of two words, and the sequence's.
  constexpr int kWordsOfAClient = 3;
  for (int i = 0; i < kWordsOfAClient; ++i) {
    ASSIGN_OR_RETURN(uint32_t word, client.Word());
    PutWord(create, word);
  }
  PutWord(create, 0);  // flags
  PutChannel(create);
  PutChannel(create);
  PutWord(create, 0);  // the callback program
  PutWord(create, 1);  // one way to call back:
  PutWord(create, 0);  // AUTH_NONE
  ASSIGN_OR_RETURN(Answer session, Ask(socket, kCreateSession, create));
  return session.Word();
}

}  // namespace dcfs
