// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "formal/spec_check/model.h"

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/status.h"
#include "pugixml.hpp"

namespace dcfs {
namespace {

std::string_view NameOf(pugi::xml_node entry) {
  return entry.child_value("uniquename");
}

}  // namespace

Applied OperatorOf(pugi::xml_node application) {
  pugi::xml_node reference = application.child("operator").first_child();
  return {.tag = reference.name(), .uid = reference.child_value("UID")};
}

std::vector<pugi::xml_node> OperandsOf(pugi::xml_node application) {
  auto operands = application.child("operands").children();
  return {operands.begin(), operands.end()};
}

pugi::xml_node BodyOf(pugi::xml_node definition) {
  return definition.child("body").first_child();
}

int LevelOf(pugi::xml_node expression) {
  return expression.child("level").text().as_int();
}

std::vector<pugi::xml_node> Descendants(pugi::xml_node node,
                                        std::string_view tag) {
  std::vector<pugi::xml_node> found;
  pugi::xml_node at = node;
  while (true) {
    if (at.name() == tag) found.push_back(at);
    if (!at.first_child().empty()) {
      at = at.first_child();
      continue;
    }
    while (at != node && !at.next_sibling()) at = at.parent();
    if (at == node) return found;
    at = at.next_sibling();
  }
}

absl::StatusOr<Model> Model::Parse(
    std::string_view document,
    absl::btree_map<std::string, std::string> files) {
  Model model(std::make_unique<pugi::xml_document>(), std::move(files));
  pugi::xml_parse_result parsed =
      model.document_->load_buffer(document.data(), document.size());
  if (parsed.status != pugi::status_ok) {
    return InvalidArgumentErrorBuilder()
           << "the document of sany_dump: " << parsed.description();
  }
  pugi::xml_node modules = model.document_->child("sany").child("modules");
  std::string_view root_name = modules.child_value("RootModule");
  pugi::xml_node root;
  for (pugi::xml_node entry : modules.child("context").children()) {
    pugi::xml_node uid = entry.child("UID");
    pugi::xml_node symbol = uid.next_sibling();
    model.entries_.emplace(uid.text().get(), symbol);
    if (std::string_view(symbol.name()) == "ModuleNode" &&
        NameOf(symbol) == root_name) {
      root = symbol;
    }
  }
  if (!root) {
    return InvalidArgumentErrorBuilder()
           << "the document of sany_dump has no root module " << root_name;
  }
  for (pugi::xml_node reference : root.children()) {
    std::string_view tag = reference.name();
    if (tag == "OpDeclNodeRef" || tag == "UserDefinedOpKindRef") {
      std::string_view uid = reference.child_value("UID");
      model.scope_[model.Name(uid)] = uid;
    }
  }
  return model;
}

std::string_view Model::Name(std::string_view uid) const {
  return NameOf(Entry(uid));
}

std::string_view Model::Module(std::string_view uid) const {
  return Entry(uid).child("location").child_value("filename");
}

std::optional<Place> Model::PlaceOf(pugi::xml_node node) const {
  pugi::xml_node location = node.child("location");
  if (!location) return std::nullopt;
  std::string module = location.child_value("filename");
  auto file = files_.find(module);
  return Place{.file = file == files_.end() ? absl::StrCat(module, ".tla")
                                            : file->second,
               .line = location.child("line").child("begin").text().as_int()};
}

std::vector<std::pair<std::string_view, pugi::xml_node>> Model::Declarations(
    int kind) const {
  std::vector<std::pair<std::string_view, pugi::xml_node>> found;
  for (const auto &[name, uid] : scope_) {
    pugi::xml_node node = Entry(uid);
    if (std::string_view(node.name()) == "OpDeclNode" &&
        node.child("kind").text().as_int() == kind) {
      found.emplace_back(name, node);
    }
  }
  return found;
}

pugi::xml_node Model::Definition(std::string_view name) const {
  auto uid = scope_.find(name);
  if (uid == scope_.end()) return {};
  pugi::xml_node node = Entry(uid->second);
  return std::string_view(node.name()) == "UserDefinedOpKind"
             ? node
             : pugi::xml_node();
}

pugi::xml_node Model::Config(std::string_view file) const {
  return document_->child("sany").child("configs").find_child(
      [&](pugi::xml_node config) {
        return config.attribute("file").value() == file;
      });
}

std::vector<ConfigEntry> Model::ConfigEntries(std::string_view file) const {
  std::vector<ConfigEntry> entries;
  for (pugi::xml_node entry : Config(file).children()) {
    if (std::string_view(entry.name()) == "token") continue;
    entries.push_back({.kind = entry.name(),
                       .name = entry.attribute("name").value(),
                       .value = entry.attribute("value").value()});
  }
  return entries;
}

int Model::ConfigLine(std::string_view file, std::string_view name) const {
  return Config(file)
      .find_child([&](pugi::xml_node token) {
        return std::string_view(token.name()) == "token" &&
               token.child_value() == name;
      })
      .attribute("line")
      .as_int();
}

}  // namespace dcfs
