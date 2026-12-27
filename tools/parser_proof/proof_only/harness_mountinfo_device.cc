// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether a line of /proc/PID/mountinfo is of the mount on a device
// (dcfs/mount_holders.cc: MountinfoLineIs, as it is), for crux-llvm.
//
// Proved, for a connection of up to three decimal digits and for the ten from
// 1048570 on, among them the highest minor number, 2^20 - 1 (MINORBITS,
// include/linux/kdev_t.h):
// - a line whose third field has any bytes, of the length of the connection's
//   device or one more or fewer, is its mount's exactly if that field is "0:"
//   and the connection in decimal, without a '0' before it; and so whatever the
//   first two fields and those after it hold;
// - a line of fewer than three fields is not;
// - nothing outside the line is read.
//
// Not covered: white space other than ' ' in a field, longer fields around the
// device, and how a text is cut into lines.

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "bedrock/proof/crucible.h"
#include "dcfs/mount_holders.h"
#include "tools/parser_proof/text_harness.h"
#include "tools/parser_proof/written_text.h"

namespace dcfs {
namespace {

constexpr std::string_view kMajor = "0:";
constexpr size_t kBefore = 2;  // the fields before the device

struct Connection {
  uint32_t number = 0;
  size_t digits = 0;
};

// Any connection of `least` to `most`, which have `digits` digits each.
Connection AnyConnection(uint32_t least, uint32_t most, size_t digits) {
  Connection connection = {.digits = digits};
  CrucibleHavocMemory(&connection.number, sizeof(connection.number));
  AssumeText(connection.number >= least && connection.number <= most);
  return connection;
}

// Whether `device` is 0:`connection`: the plain reference, which reads the
// number that MountinfoLineIs writes.
bool DeviceIs(std::string_view device, const Connection &connection) {
  if (device.size() != kMajor.size() + connection.digits) return false;
  bool same = SameText(device.substr(0, kMajor.size()), kMajor);
  uint32_t number = 0;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (char digit : device.substr(kMajor.size())) {
    same &= IsDecimalDigit(digit);
    number = (number * kDecimal) + DigitValue(digit);
  }
  return same && number == connection.number;
}

void Check(const WrittenText &line, const Connection &connection, bool want) {
  bool is = MountinfoLineIs(ExactText(line).view(), connection.number);
  CheckText(is == want, "mountinfo-line-is");
#ifdef VACUITY_ACCEPT
  CheckText(!is, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  CheckText(is, "vacuity-refuse");
#endif
}

// A line whose device has `size` bytes, and `after` fields after it. The fields
// around it have three bytes, room for a device of one digit.
void ProveLine(const Connection &connection, size_t size, size_t after) {
  constexpr size_t kField = 3;
  WrittenText line;
  for (size_t i = 0; i < kBefore; ++i) {
    line.AddWord(kField);
    line.Add(' ');
  }
  size_t from = line.view().size();
  line.AddWord(size);
  bool want = DeviceIs(line.view().substr(from), connection);
  for (size_t i = 0; i < after; ++i) {
    line.Add(' ');
    line.AddWord(kField);
  }
  Check(line, connection, want);
}

void ProveConnection(const Connection &connection) {
  size_t size = kMajor.size() + connection.digits;
  ProveLine(connection, size - 1, 1);
  ProveLine(connection, size, 0);
  ProveLine(connection, size, 2);
  ProveLine(connection, size + 1, 1);
}

void ProveShort(size_t fields) {
  constexpr size_t kField = 3;
  WrittenText line;
  for (size_t i = 0; i < fields; ++i) {
    if (i != 0) line.Add(' ');
    line.AddWord(kField);
  }
  Check(line, AnyConnection(0, kDecimal - 1, 1), false);
}

}  // namespace
}  // namespace dcfs

int main() {
  constexpr size_t kFewDigits = 3;
  uint32_t least = 0;
  uint32_t end = dcfs::kDecimal;
  for (size_t digits = 1; digits <= kFewDigits; ++digits) {
    dcfs::ProveConnection(dcfs::AnyConnection(least, end - 1, digits));
    least = end;
    end *= dcfs::kDecimal;
  }
  constexpr uint32_t kNearHighest = 1048570;
  constexpr size_t kHighestDigits = 7;
  dcfs::ProveConnection(dcfs::AnyConnection(
      kNearHighest, kNearHighest + dcfs::kDecimal - 1, kHighestDigits));
  for (size_t fields = 0; fields <= dcfs::kBefore; ++fields) {
    dcfs::ProveShort(fields);
  }
  return 0;
}
