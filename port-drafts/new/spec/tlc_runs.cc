// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "formal/spec_check/tlc_runs.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/strip.h"
#include "bedrock/status.h"
#include "pugixml.hpp"

namespace dcfs {
namespace {

// The value of the attribute `name`, a label, of the target `rule`.
std::string_view LabelOf(pugi::xml_node rule, const char *name) {
  return rule.find_child_by_attribute("label", "name", name)
      .attribute("value")
      .value();
}

pugi::xml_node ListOf(pugi::xml_node rule, const char *name) {
  return rule.find_child_by_attribute("list", "name", name);
}

// The value of the attribute `name` of the target `rule`, or "" where the query
// leaves it out: it has its default.
std::string_view ValueOf(pugi::xml_node rule, const char *name) {
  return rule.find_child_by_attribute("name", name).attribute("value").value();
}

TlcRun::Target TargetOf(pugi::xml_node rule) {
  TlcRun::Target target = {
      .name = rule.attribute("name").value(),
      .outcome = "",
      .fails = !ValueOf(rule, "expect_violation").empty() ||
               ValueOf(rule, "expect_deadlock") == "true",
      .workers = std::string(ValueOf(rule, "workers"))};
  if (target.workers.empty() || target.workers == "0") {
    target.workers = ValueOf(rule, "resources");
  }
  for (const char *name : {"expect_violation", "expect_deadlock", "tlc_args",
                           "expect_output", "coverage"}) {
    absl::StrAppend(&target.outcome, name, "=", ValueOf(rule, name), "\n");
    for (pugi::xml_node item :
         rule.find_child_by_attribute("name", name).children()) {
      absl::StrAppend(&target.outcome, "  ", item.attribute("value").value(),
                      "\n");
    }
  }
  return target;
}

bool IsRule(pugi::xml_node rule, std::string_view kind) {
  return rule.attribute("class").value() == kind;
}

}  // namespace

absl::StatusOr<std::vector<TlcRun>> ParseTlcRuns(std::string_view query) {
  pugi::xml_document document;
  pugi::xml_parse_result parsed =
      document.load_buffer(query.data(), query.size());
  if (!parsed) {
    return InvalidArgumentErrorBuilder()
           << "the query's XML: " << parsed.description();
  }
  auto rules = document.child("query").children("rule");
  absl::flat_hash_map<std::string_view, std::string_view> outputs;
  for (pugi::xml_node rule : rules) {
    if (!IsRule(rule, "genrule")) continue;
    outputs[rule.attribute("name").value()] =
        ListOf(rule, "outs").first_child().attribute("value").value();
  }
  // //formal:known_bugs/x.tla is formal/known_bugs/x.tla.
  auto path = [&](std::string_view label) {
    auto output = outputs.find(label);
    if (output != outputs.end()) label = output->second;
    return absl::StrReplaceAll(absl::StripPrefix(label, "//"), {{":", "/"}});
  };
  std::vector<TlcRun> runs;
  for (pugi::xml_node rule : rules) {
    if (!IsRule(rule, "_tlc_test")) continue;
    TlcRun run = {.spec = path(LabelOf(rule, "spec")),
                  .config = path(LabelOf(rule, "config")),
                  .sources = {},
                  .target = TargetOf(rule)};
    for (pugi::xml_node source : ListOf(rule, "srcs").children()) {
      run.sources.push_back(path(source.attribute("value").value()));
    }
    runs.push_back(std::move(run));
  }
  return runs;
}

}  // namespace dcfs
