// SPDX-License-Identifier: MIT
#ifndef DCFS_THIRD_PARTY_DEBIAN_TESTONLY_TAR_BUILDER_H_
#define DCFS_THIRD_PARTY_DEBIAN_TESTONLY_TAR_BUILDER_H_

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace dcfs::tar_tree {

// Writes a tar header by header, so a test can make what GNU tar will not
// (a hard link out of the tree, a long name in each of the formats).
class TarBuilder {
 public:
  // `gnu`: headers carry the GNU magic ("ustar  ") and no name prefix; else
  // the POSIX one.
  explicit TarBuilder(bool gnu = false) : gnu_(gnu) {}

  // The permission bits and mtime (seconds) of the members added from now on
  // (0644 and 0 at first).
  TarBuilder &Mode(unsigned mode) {
    mode_ = mode;
    return *this;
  }
  TarBuilder &Mtime(long long mtime) {
    mtime_ = mtime;
    return *this;
  }

  // The mode and mtime fields of the members added from now on, written as
  // given (for a form that is not octal, as a base-256 mtime).
  TarBuilder &RawFields(std::string_view mode, std::string_view mtime) {
    raw_mode_ = std::string(mode);
    raw_mtime_ = std::string(mtime);
    return *this;
  }

  // A member with `name` (at most 100 bytes) and, for a link, its target.
  TarBuilder &File(std::string_view name, std::string_view contents = "");
  TarBuilder &Dir(std::string_view name);
  TarBuilder &Symlink(std::string_view name, std::string_view target);
  TarBuilder &Hardlink(std::string_view name, std::string_view target);

  // A member with an arbitrary typeflag (NUL, as old v7 tars write a file).
  TarBuilder &Typed(char type, std::string_view name);

  // A POSIX header whose name is `prefix` + "/" + `name`.
  TarBuilder &Prefixed(std::string_view prefix, std::string_view name);
  // A GNU long-name ('L') or long-link ('K') member for the next member.
  TarBuilder &GnuLong(char type, std::string_view value);
  // A pax extended header ('x', or 'g' for all the next) of key=value records.
  TarBuilder &Pax(
      char type,
      const std::vector<std::pair<std::string, std::string>> &records);

  // The same with `body` as the records, as written (for a bad one).
  TarBuilder &PaxBody(char type, std::string_view body);

  // The tar so far, without the end-of-archive blocks.
  const std::string &Unterminated() const { return data_; }
  // The tar so far and its two zero blocks.
  std::string Finish() const;

 private:
  void Member(std::string_view name, char type, std::string_view link,
              std::string_view prefix, std::string_view contents);

  bool gnu_;
  unsigned mode_ = 0644;
  long long mtime_ = 0;
  std::string raw_mode_;
  std::string raw_mtime_;
  std::string data_;
};

}  // namespace dcfs::tar_tree

#endif  // DCFS_THIRD_PARTY_DEBIAN_TESTONLY_TAR_BUILDER_H_
