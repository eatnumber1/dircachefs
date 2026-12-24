// Known-bad input of optional_ref_argument.query: a parameter that is a
// reference to a const std::optional, for a small and for a large type, and
// through an alias.
#include <optional>
#include <string>

namespace dcfs {

using MaybeName = std::optional<std::string>;

void Small(const std::optional<int> &value);  // HIT

void Large(const std::optional<std::string> &name);  // HIT

void Aliased(const MaybeName &name);  // HIT

}  // namespace dcfs
