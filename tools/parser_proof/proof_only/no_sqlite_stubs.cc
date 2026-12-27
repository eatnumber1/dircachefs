// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// SQLite, which the proofs that link this never reach: each function of its
// that dcfs calls is a check that fails. crux-llvm cannot read SQLite's own
// code (@bedrock//bedrock/proof:bitcode.bzl), and what dcfs does where a server
// forgets a file with its last name (Context::hidden_files) refers to
// statements that no other stub of theirs stands for. Their Context has no such
// files, so none of it runs, which is proved here and not assumed.
//
// Only the names are SQLite's: with other parameters than a call gives, crux
// fails the call itself.
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

void NotReached() { Check(false, "sqlite-reached"); }

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, as
// the symbols that they override (the `__asm__`).
void BindBlob64() __asm__("sqlite3_bind_blob64");
void BindBlob64() { NotReached(); }
void BindInt64() __asm__("sqlite3_bind_int64");
void BindInt64() { NotReached(); }
void BindNull() __asm__("sqlite3_bind_null");
void BindNull() { NotReached(); }
void BindText64() __asm__("sqlite3_bind_text64");
void BindText64() { NotReached(); }
void Changes64() __asm__("sqlite3_changes64");
void Changes64() { NotReached(); }
void ClearBindings() __asm__("sqlite3_clear_bindings");
void ClearBindings() { NotReached(); }
void ColumnBlob() __asm__("sqlite3_column_blob");
void ColumnBlob() { NotReached(); }
void ColumnBytes() __asm__("sqlite3_column_bytes");
void ColumnBytes() { NotReached(); }
void ColumnInt64() __asm__("sqlite3_column_int64");
void ColumnInt64() { NotReached(); }
void ColumnName() __asm__("sqlite3_column_name");
void ColumnName() { NotReached(); }
void ColumnText() __asm__("sqlite3_column_text");
void ColumnText() { NotReached(); }
void ColumnType() __asm__("sqlite3_column_type");
void ColumnType() { NotReached(); }
void DbFilename() __asm__("sqlite3_db_filename");
void DbFilename() { NotReached(); }
void DbHandle() __asm__("sqlite3_db_handle");
void DbHandle() { NotReached(); }
void Errmsg() __asm__("sqlite3_errmsg");
void Errmsg() { NotReached(); }
void Errstr() __asm__("sqlite3_errstr");
void Errstr() { NotReached(); }
void ExpandedSql() __asm__("sqlite3_expanded_sql");
void ExpandedSql() { NotReached(); }
void ExtendedErrcode() __asm__("sqlite3_extended_errcode");
void ExtendedErrcode() { NotReached(); }
void FileControl() __asm__("sqlite3_file_control");
void FileControl() { NotReached(); }
void Finalize() __asm__("sqlite3_finalize");
void Finalize() { NotReached(); }
void Free() __asm__("sqlite3_free");
void Free() { NotReached(); }
void GetAutocommit() __asm__("sqlite3_get_autocommit");
void GetAutocommit() { NotReached(); }
void PrepareV3() __asm__("sqlite3_prepare_v3");
void PrepareV3() { NotReached(); }
void Reset() __asm__("sqlite3_reset");
void Reset() { NotReached(); }
void Sql() __asm__("sqlite3_sql");
void Sql() { NotReached(); }
void Step() __asm__("sqlite3_step");
void Step() { NotReached(); }
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
