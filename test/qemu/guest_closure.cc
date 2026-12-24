// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest_closure.h"

#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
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
  absl::btree_set<std::string> names;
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

absl::btree_map<std::string, std::vector<std::string>> GuestClosures(
    const GuestClosureTexts &texts) {
  absl::btree_map<std::string, std::vector<std::string>> direct;
  for (const auto &[name, text] : texts) {
    if (name != "init") direct[name] = GuestClosureNames(text, texts);
  }
  absl::btree_map<std::string, std::vector<std::string>> closures;
  for (const auto &[name, ignored] : direct) {
    absl::btree_set<std::string> seen;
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
  absl::btree_set<std::string> roles(image.begin(), image.end());
  roles.insert(std::string(kRamDisks));
  roles.insert(std::string(kSystemd));
  std::vector<std::string> named = GuestClosureNames(init_text, texts);
  if (absl::btree_set<std::string>(named.begin(), named.end()) != roles) {
    return absl::FailedPreconditionError(absl::StrCat(
        "guest/init names {", absl::StrJoin(named, " "),
        "}, and the image, RAM disks and a systemd image account for {",
        absl::StrJoin(roles, " "), "}"));
  }
  return absl::OkStatus();
}

// An error if a script of the image names another: the image holds each alone.
absl::Status CheckImageNamesNothing(
    const absl::btree_map<std::string, std::vector<std::string>> &closures,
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

absl::btree_set<std::string> GuestHelpersNamed(
    const GuestClosureTexts &texts, const std::vector<std::string> &files,
    const absl::btree_set<std::string> &rare) {
  absl::btree_set<std::string> named;
  for (const std::string &file : files) {
    for (std::string_view line : absl::StrSplit(texts.at(file), '\n')) {
      line = absl::StripLeadingAsciiWhitespace(line);
      if (absl::StartsWith(line, "#")) continue;
      for (const std::string &helper : rare) {
        if (NamesHere(line, helper)) named.insert(helper);
      }
    }
  }
  return named;
}

namespace {

// An error naming the line of `files` that builds a name under /bin/ from a
// variable, unless it says why that is no rare helper.
absl::Status CheckNoBuiltNames(const GuestClosureTexts &texts,
                               const std::vector<std::string> &files,
                               const absl::btree_set<std::string> &rare) {
  for (const std::string &file : files) {
    for (std::string_view line : absl::StrSplit(texts.at(file), '\n')) {
      std::string_view code = absl::StripLeadingAsciiWhitespace(line);
      bool built = absl::StrContains(code, "/bin/$") ||
                   absl::StrContains(code, "/bin/\"$");
      if (built && !absl::StartsWith(code, "#") &&
          !absl::StrContains(code, "# helper-name-ok")) {
        return absl::FailedPreconditionError(absl::StrCat(
            file, ": a name under bin/ built from a variable (", code,
            "), which no search of the scripts can follow; fix: write the "
            "program's name in the line, or end the line with ",
            "# helper-name-ok: <why it is not one of ",
            absl::StrJoin(rare, " "), ">"));
      }
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::Status CheckGuestHelpers(const GuestClosureTexts &texts,
                               const std::vector<std::string> &files,
                               const absl::btree_set<std::string> &rare,
                               const absl::btree_set<std::string> &provided) {
  if (absl::Status built = CheckNoBuiltNames(texts, files, rare); !built.ok()) {
    return built;
  }
  absl::btree_set<std::string> named = GuestHelpersNamed(texts, files, rare);
  for (const std::string &helper : named) {
    if (!provided.contains(helper)) {
      return absl::FailedPreconditionError(
          absl::StrCat("the guest's scripts name ", helper,
                       ", which its image does not hold; fix: add ", helper,
                       " to the script's entry of GUEST_HELPERS_OF_SCRIPT in "
                       "test/qemu/guest_helpers.bzl"));
    }
  }
  for (const std::string &helper : provided) {
    if (!rare.contains(helper)) {
      return absl::FailedPreconditionError(
          absl::StrCat(helper,
                       " is not a rare helper (RARE_GUEST_HELPERS in "
                       "test/qemu/guest_helpers.bzl)"));
    }
    if (!named.contains(helper)) {
      return absl::FailedPreconditionError(absl::StrCat(
          "the guest's image holds ", helper, " and none of its scripts (",
          absl::StrJoin(files, " "), ") names it; fix: delete ", helper,
          " from GUEST_HELPERS_OF_SCRIPT in test/qemu/guest_helpers.bzl"));
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<GuestClosureScripts> GuestClosureScriptsFor(
    const GuestClosureTexts &texts, std::string_view script, bool ram_disks,
    bool systemd, const std::vector<std::string> &image,
    const absl::btree_map<std::string, std::string> &helpers) {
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
  absl::btree_set<std::string> files;
  for (const std::string &wanted :
       {std::string(script), std::string(ram_disks ? kRamDisks : ""),
        std::string(systemd ? kSystemd : "")}) {
    if (wanted.empty()) continue;
    files.insert(wanted);
    files.insert(closures.at(wanted).begin(), closures.at(wanted).end());
  }
  GuestClosureScripts scripts;
  scripts.list.assign(files.begin(), files.end());
  absl::btree_map<std::string, std::string> archived;
  for (const std::string &file : files) {
    if (!absl::c_linear_search(image, file)) archived[file] = texts.at(file);
  }
  scripts.archive = ScriptsArchive(archived, helpers);
  return scripts;
}

}  // namespace dcfs
