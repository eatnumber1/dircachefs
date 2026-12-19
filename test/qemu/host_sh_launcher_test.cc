// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// host_sh_launcher: it refuses to run without DCFS_HOST_TOOLS, makes PATH
// exactly the tools' directory, hands the script its arguments, returns the
// script's exit status, and runs it under a shell that has no command but the
// declared ones. Environment: LAUNCHER, DCFS_HOST_TOOLS (the real
// //test/qemu:host_tools), both runfiles paths.
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/syscalls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

constexpr int kRefused = 2;
constexpr int kNotFound = 127;
constexpr size_t kShebangLimit = 255;  // BINPRM_BUF_SIZE less one.
constexpr size_t kShebangMargin = 32;
constexpr size_t kStagedPartLength = 40;  // a name part of a deep staged path

// Runs the launcher on a script of `body`, with `args`, and DCFS_HOST_TOOLS as
// `tools` (not set when empty). The environment holds nothing else but a
// PATH that no script may see.
ScriptOutcome RunLauncher(const std::string &body,
                          const std::vector<std::string> &args,
                          std::optional<std::string> tools,
                          bool with_script = true) {
  absl::StatusOr<std::string> directory = ScriptNewDirectory("launch");
  EXPECT_TRUE(directory.ok()) << directory.status();
  std::string script = *directory + "/script.sh";
  EXPECT_TRUE(ScriptWriteFile(script, body).ok());
  // What the user's login gives programs that run a command by $SHELL: a
  // shell that puts the machine's PATH back (BASH_ENV is bash's zshenv).
  std::string restore = *directory + "/restore-path";
  EXPECT_TRUE(ScriptWriteFile(restore, "PATH=/usr/bin:/bin\n").ok());
  std::vector<std::pair<std::string, std::string>> environment = {
      {"PATH", "/nonexistent-machine-path"},
      {"SHELL", "/bin/bash"},
      {"BASH_ENV", restore}};
  if (tools.has_value()) environment.emplace_back("DCFS_HOST_TOOLS", *tools);
  std::vector<std::string> argv;
  if (with_script) argv.push_back(script);
  argv.insert(argv.end(), args.begin(), args.end());
  ScriptOptions options;
  options.environment = environment;
  options.replace_environment = true;
  absl::StatusOr<ScriptOutcome> outcome =
      RunScript(ScriptPathFromEnv("LAUNCHER"), argv, options);
  EXPECT_TRUE(outcome.ok()) << outcome.status();
  return outcome.ok() ? *outcome : ScriptOutcome{.exit_code = -1};
}

// DCFS_HOST_TOOLS as a test of host_sh_test has it: relative to the working
// directory, which the launcher makes absolute.
std::string RelativeTools() { return ScriptEnv("DCFS_HOST_TOOLS"); }

std::string ToolsDirectory() {
  std::string tools = ScriptPathFromEnv("DCFS_HOST_TOOLS");
  return tools.substr(0, tools.rfind('/'));
}

TEST(HostShLauncher, RefusesWithoutHostTools) {
  ScriptOutcome outcome = RunLauncher("echo ran\n", {}, std::nullopt);
  EXPECT_EQ(outcome.exit_code, kRefused);
  EXPECT_THAT(outcome.output, testing::HasSubstr("DCFS_HOST_TOOLS"));
  EXPECT_THAT(outcome.output, testing::Not(testing::HasSubstr("ran")));
}

TEST(HostShLauncher, RefusesAnEmptyHostTools) {
  ScriptOutcome outcome = RunLauncher("echo ran\n", {}, "");
  EXPECT_EQ(outcome.exit_code, kRefused);
  EXPECT_THAT(outcome.output, testing::HasSubstr("DCFS_HOST_TOOLS"));
}

TEST(HostShLauncher, RefusesWithoutAScript) {
  ScriptOutcome outcome =
      RunLauncher("", {}, RelativeTools(), /*with_script=*/false);
  EXPECT_EQ(outcome.exit_code, kRefused);
  EXPECT_THAT(outcome.output, testing::HasSubstr("usage"));
}

TEST(HostShLauncher, ExitsNotFoundWhenTheToolsHaveNoShell) {
  absl::StatusOr<std::string> tools = ScriptNewDirectory("no_shell");
  ASSERT_TRUE(tools.ok()) << tools.status();
  ASSERT_TRUE(ScriptWriteFile(*tools + "/APPLETS", "sh\n").ok());
  ScriptOutcome outcome = RunLauncher("echo ran\n", {}, *tools + "/APPLETS");
  EXPECT_EQ(outcome.exit_code, kNotFound);
  EXPECT_THAT(outcome.output, testing::Not(testing::HasSubstr("ran")));
}

// DCFS_HOST_TOOLS names the file that marks the tools' directory: a test
// whose runfiles lack it is refused, since the directory it names may then be
// one the sandbox staged without it, under a path too deep to resolve.
TEST(HostShLauncher, RefusesHostToolsThatNameNoFile) {
  ScriptOutcome outcome = RunLauncher("echo ran\n", {}, "/nonexistent/APPLETS");
  EXPECT_EQ(outcome.exit_code, kRefused);
  EXPECT_THAT(outcome.output, testing::HasSubstr("/nonexistent/APPLETS"));
  EXPECT_THAT(outcome.output, testing::Not(testing::HasSubstr("ran")));
}

TEST(HostShLauncher, PathIsTheToolsDirectoryAlone) {
  for (const std::string &tools :
       {ScriptPathFromEnv("DCFS_HOST_TOOLS"), RelativeTools()}) {
    ScriptOutcome outcome = RunLauncher("echo \"$PATH\"\n", {}, tools);
    EXPECT_EQ(outcome.exit_code, 0) << tools;
    EXPECT_EQ(outcome.output, ToolsDirectory() + "\n") << tools;
  }
}

// A fake script written with `#!$PATH/sh` is run by the kernel, which reads
// that line only up to 255 bytes: the launcher refuses a directory that would
// make every fake fail to run, and this test's own path leaves room.
TEST(HostShLauncher, TheShebangLineFitsTheKernelsLimit) {
  // A real directory too deep for the line: no link leads to a shorter one.
  absl::StatusOr<std::string> deep = ScriptNewDirectory("too_deep");
  ASSERT_TRUE(deep.ok()) << deep.status();
  while (deep->size() <= kShebangLimit) {
    absl::StrAppend(&*deep, "/", std::string(kStagedPartLength, 'd'));
    ASSERT_TRUE(syscalls::mkdir(*deep, 0755).ok()) << *deep;
  }
  ASSERT_TRUE(ScriptWriteFile(*deep + "/APPLETS", "sh\n").ok());
  ScriptOutcome outcome = RunLauncher("echo ran\n", {}, *deep + "/APPLETS");
  EXPECT_EQ(outcome.exit_code, kRefused);
  EXPECT_THAT(outcome.output, testing::HasSubstr("#!"));
  size_t line = std::string("#!").size() + ToolsDirectory().size() +
                std::string("/sh").size();
  EXPECT_LE(line, kShebangLimit - kShebangMargin)
      << "a written shebang is " << line << " bytes";
}

// A sandbox stages the tools as links under a long path (the runfiles of a
// deep test, under the sandbox's own directory): the directory named would
// not fit a #! line, but the one the files are in does, and is used.
TEST(HostShLauncher, ALongStagedToolsPathRunsFromTheRealDirectory) {
  absl::StatusOr<std::string> real =
      syscalls::realpath(ScriptPathFromEnv("DCFS_HOST_TOOLS"));
  ASSERT_TRUE(real.ok()) << real.status();
  absl::StatusOr<std::string> staged = ScriptNewDirectory("staged");
  ASSERT_TRUE(staged.ok()) << staged.status();
  std::string deep = *staged;
  while (deep.size() <= kShebangLimit) {
    absl::StrAppend(&deep, "/", std::string(kStagedPartLength, 'd'));
    ASSERT_TRUE(syscalls::mkdir(deep, 0755).ok()) << deep;
  }
  std::string applets = absl::StrCat(deep, "/APPLETS");
  ASSERT_TRUE(syscalls::symlink(*real, applets).ok());
  ScriptOutcome outcome = RunLauncher("echo \"$PATH\"\n", {}, applets);
  EXPECT_EQ(outcome.exit_code, 0) << outcome.output;
  EXPECT_EQ(outcome.output, real->substr(0, real->rfind('/')) + "\n");
}

// A real directory that holds a name APPLETS does not declare (a link an
// earlier build of host_tools left: Bazel does not remove an output no longer
// declared) is refused, not put on PATH, where that name would run.
TEST(HostShLauncher, ARealDirectoryWithAnUndeclaredNameIsRefused) {
  absl::StatusOr<std::string> sh = syscalls::realpath(ToolsDirectory() + "/sh");
  ASSERT_TRUE(sh.ok()) << sh.status();
  absl::StatusOr<std::string> real = ScriptNewDirectory("real_tools");
  ASSERT_TRUE(real.ok()) << real.status();
  ASSERT_TRUE(ScriptWriteFile(*real + "/APPLETS", "sh\n").ok());
  ASSERT_TRUE(syscalls::symlink(*sh, *real + "/sh").ok());
  ASSERT_TRUE(syscalls::symlink(*sh, *real + "/od").ok());
  absl::StatusOr<std::string> staged = ScriptNewDirectory("staged_stale");
  ASSERT_TRUE(staged.ok()) << staged.status();
  std::string deep = *staged;
  while (deep.size() <= kShebangLimit) {
    absl::StrAppend(&deep, "/", std::string(kStagedPartLength, 'd'));
    ASSERT_TRUE(syscalls::mkdir(deep, 0755).ok()) << deep;
  }
  std::string applets = absl::StrCat(deep, "/APPLETS");
  ASSERT_TRUE(syscalls::symlink(*real + "/APPLETS", applets).ok());
  ScriptOutcome outcome = RunLauncher("echo ran\n", {}, applets);
  EXPECT_EQ(outcome.exit_code, kRefused) << outcome.output;
  EXPECT_THAT(outcome.output,
              testing::HasSubstr("names APPLETS does not declare: od;"));
  EXPECT_THAT(outcome.output, testing::Not(testing::HasSubstr("ran")));
}

// A staged link to a file whose directory holds no APPLETS is not a tools
// directory: the launcher refuses, naming the file it could not read.
TEST(HostShLauncher, ARealDirectoryWithoutAppletsIsRefused) {
  absl::StatusOr<std::string> real = ScriptNewDirectory("no_applets");
  ASSERT_TRUE(real.ok()) << real.status();
  ASSERT_TRUE(ScriptWriteFile(*real + "/OTHER", "sh\n").ok());
  absl::StatusOr<std::string> staged = ScriptNewDirectory("staged_none");
  ASSERT_TRUE(staged.ok()) << staged.status();
  std::string deep = *staged;
  while (deep.size() <= kShebangLimit) {
    absl::StrAppend(&deep, "/", std::string(kStagedPartLength, 'd'));
    ASSERT_TRUE(syscalls::mkdir(deep, 0755).ok()) << deep;
  }
  std::string applets = absl::StrCat(deep, "/APPLETS");
  ASSERT_TRUE(syscalls::symlink(*real + "/OTHER", applets).ok());
  ScriptOutcome outcome = RunLauncher("echo ran\n", {}, applets);
  EXPECT_EQ(outcome.exit_code, kRefused) << outcome.output;
  EXPECT_THAT(outcome.output, testing::HasSubstr(*real + "/APPLETS"));
  EXPECT_THAT(outcome.output, testing::Not(testing::HasSubstr("ran")));
}

TEST(HostShLauncher, ArgumentsReachTheScript) {
  ScriptOutcome outcome =
      RunLauncher("echo \"$#:$1:$2\"\n", {"a b", "c"}, RelativeTools());
  EXPECT_EQ(outcome.output, "2:a b:c\n");
}

TEST(HostShLauncher, TheScriptsExitStatusIsReturned) {
  EXPECT_EQ(RunLauncher("exit 7\n", {}, RelativeTools()).exit_code, 7);
  EXPECT_EQ(RunLauncher("exit 0\n", {}, RelativeTools()).exit_code, 0);
}

// A script that has find run `command` on a file, and exits 127 when find
// says there is no such program (GNU find's own status does not say).
std::string FindRunning(const std::string &command) {
  return "x=$(find /dev/null -exec " + command +
         " {} \\; 2>&1); case $x in *'No such file'*) exit 127;; esac";
}

// A script that has tar run `command` on a member as it extracts, which tar
// does by $SHELL -c, and exits 127 when that shell says it has no such command.
std::string TarRunning(const std::string &command) {
  return "d=$(mktemp -d) && cd $d && echo x >f && "
         "x=$(tar -cf - f | tar -xf - --to-command='" +
         command + "' 2>&1); case $x in *'not found'*) exit 127;; esac";
}

// A script that has install -s run strip (by PATH), and exits 127 when the
// failure is that no strip is found: any other outcome ran something.
std::string InstallStripping() {
  return "d=$(mktemp -d) && cd $d && echo x >f && x=$(install -s f g 2>&1); "
         "case $x in *strip*'No such file'*) exit 127;; esac";
}

// Debian's busybox runs its own applets before it looks at PATH, whether it is
// the shell or a program that runs another (env, timeout, find): a command
// that is no declared link is not found, even when busybox has an applet of
// that name (cpio, which the tests declare to be absent, and od).
TEST(HostShLauncher, AnUndeclaredAppletIsNotFound) {
  std::vector<std::string> commands = {"cpio -h",
                                       "od -h",
                                       "find . | cpio -o",
                                       "env od -h",
                                       "timeout 5 cpio --help",
                                       FindRunning("od -c"),
                                       "env sh -c 'cpio -h'",
                                       "env -u X FOO=1 sh -c 'od -h'"};
  for (const std::string &command : commands) {
    ScriptOutcome outcome = RunLauncher(command + "\n", {}, RelativeTools());
    EXPECT_EQ(outcome.exit_code, kNotFound) << command;
  }
  ScriptOutcome declared =
      RunLauncher("cat /dev/null && echo ok\n", {}, RelativeTools());
  EXPECT_EQ(declared.output, "ok\n");
}

// The names busybox has that run a command by name (not a program with a
// path), each with a line that has it run `od`, which is undeclared. A name
// in the declared tools that is on the list and not here fails, so an applet
// added to HOST_TOOL_APPLETS that execs gets its line.
const std::map<std::string, std::string> &ExecCapable() {
  static const std::map<std::string, std::string> kCommands = {
      {"env", "env od -h"},
      {"timeout", "timeout 5 od -h"},
      {"find", FindRunning("od -h")},
      {"sh", "sh -c 'od -h'"},
      {"install", InstallStripping()},
      {"tar", TarRunning("od -h")},
      {"xargs", "echo x | xargs od -h"},
      {"nohup", "nohup od -h"},
      {"nice", "nice od -h"},
      {"ionice", "ionice od -h"},
      {"setsid", "setsid od -h"},
      {"chroot", "chroot / od -h"},
      {"flock", "flock /dev/null od -h"},
      {"watch", "watch od -h"},
      {"time", "time od -h"},
      {"taskset", "taskset 1 od -h"},
      {"nsenter", "nsenter od -h"},
      {"unshare", "unshare od -h"},
      {"su", "su -c od root"},
      {"runuser", "runuser -u root od"},
      {"start-stop-daemon", "start-stop-daemon -S -x od"},
      {"run-parts", "run-parts /nonexistent"},
      {"script", "script -c od /dev/null"},
  };
  return kCommands;
}

// The declared names that run no command of their own. awk runs one only by
// system() or a pipe, through the machine's /bin/sh, which the scripts'
// command-word check refuses in an awk program (host_script_commands_test).
const std::set<std::string> &RunsNoCommand() {
  static const std::set<std::string> kNames = {
      "awk", "basename",  "cat",     "chmod",  "cmp",  "cp",       "cut",
      "dd",  "diff",      "dirname", "grep",   "gzip", "head",     "ln",
      "ls",  "mkdir",     "mkfifo",  "mktemp", "mv",   "readlink", "rm",
      "sed", "sha256sum", "sleep",   "sort",   "stat", "tail",     "tee",
      "tr",  "truncate",  "wc"};
  return kNames;
}

// Every declared name is exactly one of: one that runs a command (ExecCapable,
// which then finds no undeclared applet) and one that runs none. So a name
// added to HOST_TOOL_APPLETS has to be classified, by someone who looked.
TEST(HostShLauncher, EveryDeclaredNameIsClassifiedOnce) {
  absl::StatusOr<std::string> names =
      ScriptReadFile(ScriptPathFromEnv("DCFS_HOST_TOOLS"));
  ASSERT_TRUE(names.ok()) << names.status();
  int tried = 0;
  for (const std::string &name : std::vector<std::string>(
           absl::StrSplit(*names, '\n', absl::SkipEmpty()))) {
    int classes = static_cast<int>(ExecCapable().contains(name)) +
                  static_cast<int>(RunsNoCommand().contains(name));
    EXPECT_EQ(classes, 1) << name << " is in " << classes << " of the lists";
    if (!ExecCapable().contains(name)) continue;
    ScriptOutcome outcome =
        RunLauncher(ExecCapable().at(name) + "\n", {}, RelativeTools());
    EXPECT_EQ(outcome.exit_code, kNotFound) << name;
    ++tried;
  }
  EXPECT_GE(tried, 5);  // env, find, sh, tar and timeout.
}

}  // namespace
}  // namespace dcfs
