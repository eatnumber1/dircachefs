// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TESTONLY_SCHEMA_BEFORE_MARK_H_
#define DCFS_TESTONLY_SCHEMA_BEFORE_MARK_H_

#include <string_view>

namespace dcfs {

// Gives a cache of this schema the tables of schema 24, which are those of 23
// too, the last without a CacheMark: a test then says which of the two it is
// (cache_state.schema_version).
inline constexpr std::string_view kToTheSchemaBeforeTheMark =
    "DROP TABLE noted_directories;"
    "DROP TABLE taken_name;"
    "DROP TABLE late_objects;"
    "DROP TABLE hidden_name_key;"
    "ALTER TABLE cache_state DROP COLUMN missed_boot_id;"
    "ALTER TABLE cache_state DROP COLUMN made_on_boot;"
    "DROP INDEX dentries_listed;"
    "DROP INDEX dentries_unknown;"
    "ALTER TABLE dentries DROP COLUMN d_type;"
    "ALTER TABLE dentries DROP COLUMN d_ino;"
    "CREATE INDEX dentries_unknown ON dentries (parent) "
    "WHERE state = 'unknown';";

}  // namespace dcfs

#endif  // DCFS_TESTONLY_SCHEMA_BEFORE_MARK_H_
