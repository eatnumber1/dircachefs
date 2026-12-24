// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// host_sh_launcher: it refuses to run without DCFS_HOST_TOOLS, makes PATH
// exactly the tools' directory, hands the script its arguments, returns the
// script's exit status, and runs it under a shell that has no command but the
// declared ones. Environment: LAUNCHER, DCFS_HOST_TOOLS (the real
// //test/qemu:host_tools), both runfiles paths.
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/files.h"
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

// Links `name` (in `directory`) to what `source` names, resolved.
void LinkTo(const std::string &source, const std::string &directory,
            const std::string &name) {
  absl::StatusOr<std::string> real = syscalls::realpath(source);
  ASSERT_TRUE(real.ok()) << source << ": " << real.status();
  ASSERT_TRUE(syscalls::symlink(*real, directory + "/" + name).ok()) << name;
}

// A directory of the tools whose real path is longer than a #! line can name,
// as an output base under a deep home is: a tree laid out as the tools find
// theirs (the wrapper looks for the Debian tree three levels above), with
// links to the real tools. Returns the path of the
// APPLETS there.
std::string DeepTools(const std::string &name) {
  absl::StatusOr<std::string> base = ScriptNewDirectory(name);
  EXPECT_TRUE(base.ok()) << base.status();
  std::string deep = *base;
  while (deep.size() <= kShebangLimit) {
    absl::StrAppend(&deep, "/", std::string(kStagedPartLength, 'd'));
    EXPECT_TRUE(syscalls::mkdir(deep, 0755).ok()) << deep;
  }
  for (std::string_view directory :
       {"/third_party", "/third_party/debian", "/test", "/test/qemu",
        "/test/qemu/host_tools"}) {
    EXPECT_TRUE(syscalls::mkdir(deep + std::string(directory), 0755).ok());
  }
  LinkTo(ToolsDirectory() + "/../../../third_party/debian/trixie_host_tree",
         deep + "/third_party/debian", "trixie_host_tree");
  std::string tools = deep + "/test/qemu/host_tools";
  absl::StatusOr<std::string> names =
      ScriptReadFile(ScriptPathFromEnv("DCFS_HOST_TOOLS"));
  EXPECT_TRUE(names.ok()) << names.status();
  // A file of its own, not a link to the real one, so that no link leads to
  // a shorter directory.
  EXPECT_TRUE(ScriptWriteFile(tools + "/APPLETS", *names).ok());
  std::vector<std::string> files;
  for (std::string_view tool :
       absl::StrSplit(*names, '\n', absl::SkipEmpty())) {
    files.emplace_back(tool);
    files.push_back(absl::StrCat(tool, ".cfg"));
  }
  for (const std::string &file : files) {
    if (syscalls::stat(ToolsDirectory() + "/" + file).ok()) {
      LinkTo(ToolsDirectory() + "/" + file, tools, file);
    }
  }
  return tools + "/APPLETS";
}

TEST(HostShLauncher, PathIsTheToolsDirectoryAlone) {
  for (const std::string &tools :
       {ScriptPathFromEnv("DCFS_HOST_TOOLS"), RelativeTools()}) {
    ScriptOutcome outcome = RunLauncher("echo \"$PATH\"\n", {}, tools);
    EXPECT_EQ(outcome.exit_code, 0) << tools;
    std::string path = outcome.output.substr(0, outcome.output.size() - 1);
    EXPECT_EQ(syscalls::realpath(path).value_or(""),
              syscalls::realpath(ToolsDirectory()).value_or("x"))
        << tools;
  }
}

// A fake script written with `#!$PATH/sh` is run by the kernel, which reads
// that line only up to 255 bytes. PATH is a short link to the tools, so the
// line is as short when the tools are staged under a path longer than the
// line can hold as when they are not, and a fake written there runs.
TEST(HostShLauncher, TheShebangLineFitsTheKernelsLimit) {
  std::string applets = DeepTools("too_deep");
  ASSERT_GT(applets.size(), kShebangLimit);
  ScriptOutcome outcome = RunLauncher(
      "printf '#!%s/sh\\necho fake ran\\n' \"$PATH\" >\"${0%/*}/fake\"\n"
      "chmod 755 \"${0%/*}/fake\"\n"
      "head -n 1 \"${0%/*}/fake\"\n"
      "\"${0%/*}/fake\"\n",
      {}, applets);
  ASSERT_EQ(outcome.exit_code, 0) << outcome.output;
  std::vector<std::string> lines =
      absl::StrSplit(outcome.output, '\n', absl::SkipEmpty());
  ASSERT_EQ(lines.size(), 2) << outcome.output;
  EXPECT_LE(lines[0].size(), kShebangLimit - kShebangMargin)
      << "a written shebang is " << lines[0].size() << " bytes";
  EXPECT_EQ(lines[1], "fake ran");
}

// PATH names the tools' directory, however long its own path.
TEST(HostShLauncher, PathLeadsToTheToolsDirectoryWhateverItsLength) {
  std::string applets = DeepTools("staged");
  ScriptOutcome outcome = RunLauncher("echo \"$PATH\"\n", {}, applets);
  ASSERT_EQ(outcome.exit_code, 0) << outcome.output;
  std::string path = outcome.output.substr(0, outcome.output.size() - 1);
  EXPECT_LT(path.size(), applets.size());
  EXPECT_EQ(
      syscalls::realpath(path).value_or(""),
      syscalls::realpath(applets.substr(0, applets.rfind('/'))).value_or("x"));
}

// The directory of the short links is the user's own: a symlink in its place,
// which would lead PATH wherever its maker chose, is refused, not followed.
TEST(HostShLauncher, ASymlinkWhereTheLinkDirectoryShouldBeIsRefused) {
  std::string parent =
      absl::StrCat("/tmp/dcfs-host-tools-", syscalls::geteuid());
  // Bazel gives each test action a /tmp of its own: this removes only what an
  // earlier launch of this test made.
  if (absl::StatusOr<std::vector<std::string>> made = ListDirectory(parent);
      made.ok()) {
    for (const std::string &name : *made) {
      ASSERT_TRUE(syscalls::unlink(absl::StrCat(parent, "/", name)).ok())
          << name;
    }
    ASSERT_TRUE(syscalls::rmdir(parent).ok());
  }
  absl::StatusOr<std::string> mine = ScriptNewDirectory("mine");
  ASSERT_TRUE(mine.ok()) << mine.status();
  ASSERT_TRUE(syscalls::chmod(*mine, 0700).ok());
  ASSERT_TRUE(syscalls::symlink(*mine, parent).ok()) << parent;
  ScriptOutcome outcome = RunLauncher("echo ran\n", {}, RelativeTools());
  EXPECT_TRUE(syscalls::unlink(parent).ok());
  EXPECT_EQ(outcome.exit_code, kRefused) << outcome.output;
  EXPECT_THAT(outcome.output,
              testing::HasSubstr("fix: remove " + parent +
                                 " (another user or a stale run made it)"));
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
const absl::btree_map<std::string, std::string> &ExecCapable() {
  static const absl::NoDestructor<absl::btree_map<std::string, std::string>>
      kCommands(absl::btree_map<std::string, std::string>{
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
      });
  return (*kCommands);
}

// The declared names that run no command of their own. awk runs one only by
// system() or a pipe, through the machine's /bin/sh, which the scripts'
// command-word check refuses in an awk program (host_script_commands_test).
const absl::btree_set<std::string> &RunsNoCommand() {
  static const absl::NoDestructor<absl::btree_set<std::string>> kNames(
      absl::btree_set<std::string>{
          "awk", "basename",  "cat",     "chmod",  "cmp",  "cp",       "cut",
          "dd",  "diff",      "dirname", "grep",   "gzip", "head",     "ln",
          "ls",  "mkdir",     "mkfifo",  "mktemp", "mv",   "readlink", "rm",
          "sed", "sha256sum", "sleep",   "sort",   "stat", "tail",     "tee",
          "tr",  "truncate",  "wc"});
  return (*kNames);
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
