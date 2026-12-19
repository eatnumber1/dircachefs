// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Not implemented yet: every encoder returns zeroes and the decoder refuses,
// so that dcfs/fuse_wire_test.cc fails first.
#include "dcfs/fuse_wire.h"

#include <sys/stat.h>
#include <sys/statvfs.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"

namespace dcfs {

WireTimeout ToWireTimeout(absl::Duration /*timeout*/) { return {}; }

absl::StatusOr<ReplyError> ReplyError::FromErrno(int errnum) {
  return ReplyError(errnum);
}

WireBytes<kFuseOutHeaderSize> EncodeReplyHeader(uint64_t /*unique*/,
                                                uint32_t /*body_size*/) {
  return {};
}

WireBytes<kFuseOutHeaderSize> EncodeErrorReply(uint64_t /*unique*/,
                                               ReplyError /*error*/) {
  return {};
}

WireBytes<kFuseEntryOutSize> EncodeEntry(const EntryReply & /*entry*/) {
  return {};
}

WireBytes<kFuseAttrOutSize> EncodeAttr(const struct stat & /*attr*/,
                                       absl::Duration /*attr_timeout*/) {
  return {};
}

WireBytes<kFuseOpenOutSize> EncodeOpen(const OpenReply & /*open*/) {
  return {};
}

WireBytes<kFuseCreateOutSize> EncodeCreate(const EntryReply & /*entry*/,
                                           const OpenReply & /*open*/) {
  return {};
}

WireBytes<kFuseEightByteOutSize> EncodeWritten(uint32_t /*size*/) {
  return {};
}

WireBytes<kFuseEightByteOutSize> EncodeCopied(CopyWidth /*width*/,
                                              uint64_t /*bytes*/) {
  return {};
}

WireBytes<kFuseEightByteOutSize> EncodeLseek(int64_t /*offset*/) {
  return {};
}

WireBytes<kFuseEightByteOutSize> EncodeXattrSize(uint32_t /*size*/) {
  return {};
}

WireBytes<kFuseStatfsOutSize> EncodeStatfs(const struct statvfs & /*stats*/) {
  return {};
}

std::string EncodeIoctl(int32_t /*result*/, std::string_view /*out*/) {
  return {};
}

WireBytes<kFuseInvalInodeSize> EncodeInvalInode(uint64_t /*nodeid*/,
                                                int64_t /*offset*/,
                                                int64_t /*length*/) {
  return {};
}

bool DirentWriter::Add(std::string_view /*name*/, uint64_t /*ino*/,
                       mode_t /*mode*/, uint64_t /*next_offset*/) {
  return false;
}

bool DirentWriter::AddPlus(std::string_view /*name*/,
                           const EntryReply & /*entry*/,
                           uint64_t /*next_offset*/) {
  return false;
}

bool InitGrants::Grant(InitFlag /*flag*/) {
  granted_ = offered_ & granted_;
  return false;
}

WireBytes<kFuseInitOutSize> EncodeInit(const InitGrants & /*grants*/,
                                       const InitLimits & /*limits*/) {
  return {};
}

absl::StatusOr<DecodedRequest> DecodeDeviceMessage(
    std::span<const char> /*message*/, SessionState /*state*/) {
  return absl::UnimplementedError("DecodeDeviceMessage");
}

}  // namespace dcfs
