// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_NAMES_CORPUS_H_
#define TEST_QEMU_GUEST_NAMES_CORPUS_H_

// The names-* commands of testutil (bedrock's testutil.c) for a guest test:
// they make, check, dump and remove a tree whose names are arbitrary bytes. A
// test that calls these has @bedrock//tools/base:testutil in its data.

#include <initializer_list>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// `testutil names-<command> <arguments>`: what it printed, or an error with
// that when it did not exit 0 (it prints one line for each object that is
// wrong).
absl::StatusOr<std::string> NamesCommand(
    std::string_view command,
    std::initializer_list<std::string_view> arguments);

// OK if the trees at `a` and `b` dump identically (names-dump: names, types,
// modes, links, sizes, targets, xattrs and contents, all in hex); otherwise
// the first lines that differ.
absl::Status CompareNames(std::string_view a, std::string_view b);

// The first lines at which `a` and `b` differ, each side's marked with its
// name; empty when they are the same text.
std::string DifferingLines(std::string_view a, std::string_view b);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_NAMES_CORPUS_H_
