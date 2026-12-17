// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest_closure.h"

#include <cctype>
#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "test/qemu/cpio_newc.h"

namespace dcfs {
namespace {

// What guest/init adds for the guests that need more than the image has.
constexpr std::string_view kRamDisks = "ramdisk_lib.sh";
constexpr std::string_view kSystemd = "systemd_install.sh";

// A character a file name does not start after or end before: the word the
// name is in would be another one (my_lib.sh, xfstests.shard.awk).
bool InWord(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' ||
         c == '.' || c == '-';
}

bool NamesHere(std::string_view line, std::string_view name) {
  for (size_t at = line.find(name); at != std::string_view::npos;
       at = line.find(name, at + 1)) {
    size_t end = at + name.size();
    if ((at == 0 || !InWord(line[at - 1])) &&
        (end == line.size() || !InWord(line[end]))) {
      return true;
    }
  }
  return false;
}

}  // namespace

std::vector<std::string> GuestClosureNames(std::string_view text,
                                           const GuestClosureTexts &texts) {
  std::set<std::string> names;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    line = absl::StripLeadingAsciiWhitespace(line);
    if (absl::StartsWith(line, "#")) continue;
    // init has no extension, so any word of a line could be it: it is no one's
    // dependency but the image's.
    for (const auto &[name, ignored] : texts) {
      if (name != "init" && NamesHere(line, name)) names.insert(name);
    }
  }
  return {names.begin(), names.end()};
}

std::map<std::string, std::vector<std::string>> GuestClosures(
    const GuestClosureTexts &texts) {
  std::map<std::string, std::vector<std::string>> direct;
  for (const auto &[name, text] : texts) {
    if (name != "init") direct[name] = GuestClosureNames(text, texts);
  }
  std::map<std::string, std::vector<std::string>> closures;
  for (const auto &[name, ignored] : direct) {
    std::set<std::string> seen;
    std::vector<std::string> pending = direct[name];
    while (!pending.empty()) {
      std::string next = pending.back();
      pending.pop_back();
      if (!seen.insert(next).second) continue;
      for (const std::string &deeper : direct[next]) pending.push_back(deeper);
    }
    seen.erase(name);
    closures[name] = {seen.begin(), seen.end()};
  }
  return closures;
}

namespace {

// An error unless the names in guest/init are the image's scripts and the
// ones for the guests it prepares further: a new name needs a decision here,
// not a silent miss.
absl::Status CheckRoles(const GuestClosureTexts &texts,
                        const std::string &init_text,
                        const std::vector<std::string> &image) {
  std::set<std::string> roles(image.begin(), image.end());
  roles.insert(std::string(kRamDisks));
  roles.insert(std::string(kSystemd));
  std::vector<std::string> named = GuestClosureNames(init_text, texts);
  if (std::set<std::string>(named.begin(), named.end()) != roles) {
    return absl::FailedPreconditionError(absl::StrCat(
        "guest/init names {", absl::StrJoin(named, " "),
        "}, and the image, RAM disks and a systemd image account for {",
        absl::StrJoin(roles, " "), "}"));
  }
  return absl::OkStatus();
}

// An error if a script of the image names another: the image holds each alone.
absl::Status CheckImageNamesNothing(
    const std::map<std::string, std::vector<std::string>> &closures,
    const std::vector<std::string> &image) {
  for (const std::string &held : image) {
    if (!closures.at(held).empty()) {
      return absl::FailedPreconditionError(
          absl::StrCat(held, " is in the image and names ",
                       absl::StrJoin(closures.at(held), " ")));
    }
  }
  return absl::OkStatus();
}

}  // namespace

namespace {

// Whether `script` is a guest script that a test can run, or empty (a test
// that runs a binary of its image).
bool IsScript(const GuestClosureTexts &texts, std::string_view script) {
  return script.empty() ||
         (script != "init" && texts.contains(std::string(script)));
}

}  // namespace

absl::StatusOr<GuestClosureScripts> GuestClosureScriptsFor(
    const GuestClosureTexts &texts, std::string_view script, bool ram_disks,
    bool systemd, const std::vector<std::string> &image) {
  auto init = texts.find("init");
  if (init == texts.end()) return absl::NotFoundError("no guest/init");
  if (!IsScript(texts, script)) {
    return absl::NotFoundError(absl::StrCat(script, " is not a guest script"));
  }
  absl::Status roles = CheckRoles(texts, init->second, image);
  if (!roles.ok()) return roles;
  auto closures = GuestClosures(texts);
  absl::Status held = CheckImageNamesNothing(closures, image);
  if (!held.ok()) return held;
  std::set<std::string> files;
  for (const std::string &wanted :
       {std::string(script), std::string(ram_disks ? kRamDisks : ""),
        std::string(systemd ? kSystemd : "")}) {
    if (wanted.empty()) continue;
    files.insert(wanted);
    files.insert(closures.at(wanted).begin(), closures.at(wanted).end());
  }
  GuestClosureScripts scripts;
  scripts.list.assign(files.begin(), files.end());
  std::map<std::string, std::string> archived;
  for (const std::string &file : files) {
    if (!absl::c_linear_search(image, file)) archived[file] = texts.at(file);
  }
  scripts.archive = ScriptsArchive(archived);
  return scripts;
}

}  // namespace dcfs
