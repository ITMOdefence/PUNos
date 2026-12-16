/*
 * Compile-time checks of the libdb ABI.
 * This file only has to compile; it produces no runnable program.
 */
#include <sys/db.h>

#define SAME_TYPE(a, b) _Generic((a), b: 1, default: 0)

_Static_assert(DB_KEY_MAX_LENGTH == 64, "DB_KEY_MAX_LENGTH");
_Static_assert(DB_VALUE_MAX_SIZE == 4096, "DB_VALUE_MAX_SIZE");
_Static_assert(DB_MAX_ENTRIES == 64, "DB_MAX_ENTRIES");

_Static_assert(SAME_TYPE(((DbEntryView *)0)->key_length, usize),
               "DbEntryView.key_length type");
_Static_assert(SAME_TYPE(((DbInfo *)0)->entry_count, usize),
               "DbInfo.entry_count type");
_Static_assert(SAME_TYPE(((DbInfo *)0)->file_size, u64),
               "DbInfo.file_size type");
_Static_assert(__builtin_offsetof(DbEntryView, key) == 0,
               "DbEntryView.key offset");
_Static_assert(__builtin_offsetof(DbInfo, entry_count) == 0,
               "DbInfo.entry_count offset");
