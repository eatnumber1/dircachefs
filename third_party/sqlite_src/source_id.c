/* SPDX-License-Identifier: MIT */
/* Prints the SQLITE_SOURCE_ID of the amalgamation dcfs itself links. */
#include <stdio.h>

#include "sqlite3.h"

int main(void) {
  puts(sqlite3_sourceid());
  return 0;
}
