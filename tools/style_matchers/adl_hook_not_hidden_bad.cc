// Known-bad input of adl_hook_not_hidden.query: an ADL hook at namespace
// scope, as a declaration or a definition, for a class and for a class behind
// an alias.
#include <ostream>

namespace dcfs {

class Widget {
 public:
  int value = 0;
};

using WidgetAlias = Widget;

template <typename Sink>
void AbslStringify(Sink &sink, const Widget &widget);  // HIT

template <typename H>
H AbslHashValue(H hash, const WidgetAlias &widget) {  // HIT
  return hash;
}

void swap(Widget &left, Widget &right);  // HIT

inline void swap(WidgetAlias &left, WidgetAlias &right, int) {}  // HIT

std::ostream &operator<<(std::ostream &out, const Widget &widget) {  // HIT
  return out << widget.value;
}

}  // namespace dcfs
