// A second translation unit of door_defined_in_tu.query that includes
// door_defined_in_tu_good.h but is not door_defined_in_tu_good.cc: it defines
// none of the header's doors, rightly, and the matcher must not report them
// here (it runs only where the door source is the translation unit's file).
#include "tools/style_matchers/door_defined_in_tu_good.h"
