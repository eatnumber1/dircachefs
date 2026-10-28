// SPDX-License-Identifier: MIT
#include "third_party/debian/testonly/tar_builder.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"

namespace dcfs::tar_tree {
namespace {

constexpr size_t kBlock = 512;

void Put(std::string &header, size_t at, std::string_view text) {
  header.replace(at, text.size(), text);
}

}  // namespace

void TarBuilder::Member(std::string_view name, char type, std::string_view link,
                        std::string_view prefix, std::string_view contents) {
  std::string header(kBlock, '\0');
  Put(header, 0, name);
  Put(header, 100,
      raw_mode_.empty() ? absl::StrFormat("%07o", mode_) : raw_mode_);
  Put(header, 108, "0000000");
  Put(header, 116, "0000000");
  Put(header, 124, absl::StrFormat("%011o", contents.size()));
  Put(header, 136,
      raw_mtime_.empty() ? absl::StrFormat("%011o", mtime_) : raw_mtime_);
  header[156] = type;
  Put(header, 157, link);
  Put(header, 257,
      gnu_ ? std::string_view("ustar  \0", 8)
           : std::string_view("ustar\00000", 8));
  Put(header, 345, prefix);
  size_t sum = 8 * ' ';
  for (char c : header) sum += static_cast<unsigned char>(c);
  Put(header, 148, absl::StrFormat("%06o", sum));
  header[154] = '\0';
  header[155] = ' ';
  data_ += header;
  data_ += contents;
  data_.append((kBlock - contents.size() % kBlock) % kBlock, '\0');
}

TarBuilder &TarBuilder::File(std::string_view name, std::string_view contents) {
  Member(name, '0', "", "", contents);
  return *this;
}

TarBuilder &TarBuilder::Dir(std::string_view name) {
  Member(name, '5', "", "", "");
  return *this;
}

TarBuilder &TarBuilder::Symlink(std::string_view name,
                                std::string_view target) {
  Member(name, '2', target, "", "");
  return *this;
}

TarBuilder &TarBuilder::Hardlink(std::string_view name,
                                 std::string_view target) {
  Member(name, '1', target, "", "");
  return *this;
}

TarBuilder &TarBuilder::Typed(char type, std::string_view name) {
  Member(name, type, "", "", "");
  return *this;
}

TarBuilder &TarBuilder::Prefixed(std::string_view prefix,
                                 std::string_view name) {
  Member(name, '0', "", prefix, "");
  return *this;
}

TarBuilder &TarBuilder::GnuLong(char type, std::string_view value) {
  Member("././@LongLink", type, "", "",
         absl::StrCat(value, std::string(1, '\0')));
  return *this;
}

TarBuilder &TarBuilder::Pax(
    char type,
    const std::vector<std::pair<std::string, std::string>> &records) {
  std::string body;
  for (const auto &[key, value] : records) {
    const std::string rest = absl::StrCat(" ", key, "=", value, "\n");
    // The length counts its own digits.
    size_t length = rest.size() + 1;
    while (absl::StrCat(length).size() + rest.size() != length) {
      length = absl::StrCat(length).size() + rest.size();
    }
    absl::StrAppend(&body, length, rest);
  }
  return PaxBody(type, body);
}

TarBuilder &TarBuilder::PaxBody(char type, std::string_view body) {
  Member("PaxHeaders/x", type, "", "", body);
  return *this;
}

std::string TarBuilder::Finish() const {
  return absl::StrCat(data_, std::string(2 * kBlock, '\0'));
}

}  // namespace dcfs::tar_tree
