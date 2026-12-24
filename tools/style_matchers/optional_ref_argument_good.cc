// Known-good input of optional_ref_argument.query: absl::optional_ref for a
// large type, std::optional by value for a small one, and a reference to a
// non-const optional (an out-parameter).
#include <optional>
#include <string>

#include "absl/types/optional_ref.h"

namespace dcfs {

using MaybeName = std::optional<std::string>;

void Large(absl::optional_ref<const std::string> name);
void Small(std::optional<int> value);
void Out(std::optional<std::string> &out);
void OutAliased(MaybeName &out);

}  // namespace dcfs
