// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_UML_MCONSOLE_H_
#define TEST_QEMU_UML_MCONSOLE_H_

// The dump of a hung UML guest's tasks, as run-qemu.sh gets a QEMU guest's
// (sysrq_dump.h): at the limit, when the verdict is already HANG-SUSPECTED,
// the runner sends the sysrq keys through the guest's management console
// (mconsole), a Unix datagram socket `<uml_dir>/<umid>/mconsole` the kernel
// makes (arch/um/drivers/mconsole_kern.c, mconsole_sysrq). A request is
// struct mconsole_request (mconsole.h): magic 0xcafebabe, version 2, length,
// command. The dump ends at a line the guest prints itself, `log`, which the
// in-order requests and console put after it. Nothing here runs before the
// limit, so a guest that ends in time has no sysrq output in its dmesg.
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"

namespace dcfs {

// The kernel words that put the management console's socket at
// `./mc/mconsole` of the kernel's working directory: a path that is short
// whatever the test's directory is (a Unix socket's path holds under 108
// bytes). The runner starts the kernel in the boot's directory.
std::vector<std::string> UmlMconsoleWords();

// What the dump of a hung guest is made of, as the console shows it.
inline constexpr std::string_view kUmlDumpEndLine = "DCFS-UML-DUMP-END";

// The mconsole requests of the dump, in order: the console's log level to its
// highest (the guest runs at loglevel=3), the blocked tasks, every task, and
// the line that ends the dump (the guest is killed after it).
std::vector<std::string> UmlDumpRequests();

// One mconsole request (struct mconsole_request) for `command`.
std::string UmlMconsoleRequest(std::string_view command);

// Sends UmlDumpRequests to the management console of the guest started in
// `directory` (its working directory, the `uml_dir` of UmlMconsoleWords).
absl::Status SendUmlDump(std::string_view directory);

// What the console showed after the dump was asked for: fed its lines, it says
// whether the dump ended and whether it has what a hang is diagnosed from.
class UmlHangDump {
 public:
  void Feed(std::string_view line);

  // The dump must also have a line that matches `pattern` (an RE2 pattern,
  // found anywhere in the line): what a hang test says the kernel names, as
  // the tt line of 0007 names a task that spins on calls. May be called more
  // than once, before the lines come. An empty pattern wants nothing.
  void Expect(std::string pattern);

  // Whether the line that ends the dump (kUmlDumpEndLine) came.
  bool Ended() const { return ended_; }

  // "" when the dump has the kernel's blocked-task and all-task headers, a
  // task and a call trace, else what is missing.
  std::string Problem() const;

 private:
  bool ended_ = false;
  bool blocked_ = false;
  bool all_ = false;
  bool task_ = false;
  bool trace_ = false;
  struct Wanted {
    std::string pattern;
    bool seen = false;
  };
  std::vector<Wanted> wanted_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_UML_MCONSOLE_H_
