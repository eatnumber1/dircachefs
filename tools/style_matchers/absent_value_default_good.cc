// Known-good input of absent_value_default.query: production code, whose
// defaults are its own business (docs/style.md 1.6), is not asked.
#include <optional>

std::optional<int> SettingOf(const char *name);

int Setting() { return SettingOf("limit").value_or(0); }
