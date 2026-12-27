// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checkout that an agent works in: the main one, or a lane of it.
#ifndef DCFS_TOOLS_AGENTS_AGENT_CHECKOUT_H_
#define DCFS_TOOLS_AGENTS_AGENT_CHECKOUT_H_

#include <string>
#include <string_view>

namespace dcfs {

// `path` without empty, `.` and `..` components, as far as its text says.
std::string NormalPath(std::string_view path);

// `path` seen from `directory`, normalized.
std::string PathFrom(std::string_view directory, std::string_view path);

struct AgentCheckout {
  // Empty if the agent's directory is not known.
  std::string main;
  // Empty for an agent of the main checkout.
  std::string lane;
};

// The checkout of an agent whose project directory is `project`.
AgentCheckout CheckoutOf(std::string_view project);

// Whether `directory` is in the main checkout and in none of its lanes.
bool IsInMain(const AgentCheckout &checkout, std::string_view directory);

// Whether `directory` is in the agent's lane or the lane's `.gate` tree, or,
// for an agent of the main checkout, there.
bool IsInOwn(const AgentCheckout &checkout, std::string_view directory);

// Whose `directory` is, for a message.
std::string OwnerOf(const AgentCheckout &checkout, std::string_view directory);

}  // namespace dcfs

#endif  // DCFS_TOOLS_AGENTS_AGENT_CHECKOUT_H_
