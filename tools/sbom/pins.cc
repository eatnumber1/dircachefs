// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/sbom/pins.h"

#include <string>
#include <string_view>
#include <utility>

#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/status.h"
#include "simdjson.h"

namespace dcfs {
namespace {

using Element = simdjson::dom::element;

// The string `key` of `entry`; empty if it has none.
std::string Text(const Element &entry, std::string_view key) {
  std::string_view text;
  if (entry.at_key(key).get(text) != simdjson::SUCCESS) return "";
  return std::string(text);
}

// A key of `object`, which `where` names, that is there twice is an error:
// readers of JSON differ in which of the two they take.
absl::Status KeysOnce(const simdjson::dom::object &object,
                      std::string_view where) {
  absl::btree_set<std::string_view> keys;
  for (simdjson::dom::key_value_pair entry : object) {
    if (!keys.insert(entry.key).second) {
      return InvalidArgumentErrorBuilder()
             << "pins.json: " << where << " has '" << entry.key << "' twice";
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<simdjson::dom::object> Section(const Element &pins,
                                              std::string_view name) {
  simdjson::dom::object section;
  if (pins.at_key(name).get(section) != simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder()
           << "pins.json has no section '" << name << "'";
  }
  RETURN_IF_ERROR(KeysOnce(section, name));
  for (simdjson::dom::key_value_pair entry : section) {
    simdjson::dom::object fields;
    if (entry.value.get(fields) == simdjson::SUCCESS) {
      RETURN_IF_ERROR(KeysOnce(fields, entry.key));
    }
  }
  return section;
}

absl::StatusOr<absl::btree_map<std::string, ShippedPin>> ReadShipped(
    const Element &pins, std::string_view name) {
  ASSIGN_OR_RETURN(simdjson::dom::object section, Section(pins, name));
  absl::btree_map<std::string, ShippedPin> shipped;
  for (simdjson::dom::key_value_pair entry : section) {
    ShippedPin pin{.name = Text(entry.value, "name"),
                   .version = Text(entry.value, "version"),
                   .repo = Text(entry.value, "repo"),
                   .tag = Text(entry.value, "tag"),
                   .commit = Text(entry.value, "commit"),
                   .osv = Text(entry.value, "osv")};
    if (pin.name.empty()) pin.name = entry.key;
    simdjson::dom::element http_archive;
    if (entry.value.at_key("http_archive").get(http_archive) ==
            simdjson::SUCCESS &&
        http_archive.get(pin.http_archive) != simdjson::SUCCESS) {
      return InvalidArgumentErrorBuilder()
             << "pins.json: http_archive of " << entry.key << " in '" << name
             << "' is not true or false";
    }
    // Nor has a module that git_override pins by a commit, its version, a tag.
    bool tagged =
        !pin.tag.empty() || pin.http_archive || pin.version == pin.commit;
    if (pin.version.empty() || pin.repo.empty() || !tagged ||
        pin.commit.empty() || pin.osv.empty()) {
      return InvalidArgumentErrorBuilder()
             << "pins.json: " << entry.key << " in '" << name
             << "' needs version, repo, tag, commit and osv";
    }
    shipped.emplace(entry.key, std::move(pin));
  }
  return shipped;
}

absl::StatusOr<absl::btree_map<std::string, TestPin>> ReadTestPins(
    const Element &pins, std::string_view name) {
  ASSIGN_OR_RETURN(simdjson::dom::object section, Section(pins, name));
  absl::btree_map<std::string, TestPin> read;
  for (simdjson::dom::key_value_pair entry : section) {
    TestPin pin{.purl = Text(entry.value, "purl"),
                .kind = Text(entry.value, "kind"),
                .version = Text(entry.value, "version")};
    if (pin.purl.empty() || pin.kind.empty()) {
      return InvalidArgumentErrorBuilder()
             << "pins.json: " << entry.key << " in '" << name
             << "' needs purl and kind";
    }
    read.emplace(entry.key, std::move(pin));
  }
  return read;
}

// The entries of a section whose values are notes.
absl::StatusOr<absl::btree_map<std::string, std::string>> ReadNotes(
    const Element &pins, std::string_view name) {
  ASSIGN_OR_RETURN(simdjson::dom::object section, Section(pins, name));
  absl::btree_map<std::string, std::string> notes;
  for (simdjson::dom::key_value_pair entry : section) {
    std::string_view note;
    if (entry.value.get(note) != simdjson::SUCCESS) {
      return InvalidArgumentErrorBuilder()
             << "pins.json: " << entry.key << " in '" << name
             << "' needs a note";
    }
    notes.emplace(entry.key, note);
  }
  return notes;
}

}  // namespace

absl::StatusOr<Pins> ParsePins(std::string_view json) {
  simdjson::dom::parser parser;
  simdjson::padded_string padded(json);
  Element document;
  if (parser.parse(padded).get(document) != simdjson::SUCCESS) {
    return InvalidArgumentErrorBuilder() << "pins.json is not JSON";
  }
  simdjson::dom::object sections;
  if (document.get(sections) == simdjson::SUCCESS) {
    RETURN_IF_ERROR(KeysOnce(sections, "the file"));
  }
  Pins pins;
  ASSIGN_OR_RETURN(pins.shipped, ReadShipped(document, "shipped"));
  ASSIGN_OR_RETURN(pins.toolchain_runtime,
                   ReadShipped(document, "toolchain_runtime"));
  ASSIGN_OR_RETURN(pins.shipped_debs, ReadNotes(document, "shipped_debs"));
  ASSIGN_OR_RETURN(pins.bazel_dep, ReadTestPins(document, "bazel_dep"));
  ASSIGN_OR_RETURN(pins.repository, ReadTestPins(document, "repository"));
  ASSIGN_OR_RETURN(pins.script, ReadTestPins(document, "script"));
  absl::btree_map<std::string, std::string> build_only;
  ASSIGN_OR_RETURN(build_only, ReadNotes(document, "build_only"));
  for (const auto &[repository, note] : build_only) {
    pins.build_only.insert(repository);
  }
  return pins;
}

}  // namespace dcfs
