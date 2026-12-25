// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_REPO_FILE_H_
#define DCFS_TESTONLY_REPO_FILE_H_

#include <optional>
#include <string>
#include <string_view>

namespace dcfs {

// The text of the file at `path` (from the root a test runs in, which is the
// repository's for the files its BUILD names as data), or none if there is
// no such file. Any other failure to read fails the test that is running.
std::optional<std::string> ReadRepoFile(std::string_view path);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_REPO_FILE_H_
