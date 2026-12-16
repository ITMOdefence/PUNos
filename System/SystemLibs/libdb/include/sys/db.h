#ifndef PUNOS_SYS_DB_H
#define PUNOS_SYS_DB_H

/*
 * libdb (sys/db) - persistent key/value store on top of libfile.
 *
 * The store is a single append-only file of checksummed records with
 * compaction through a temporary file and rename. Every write is flushed to
 * storage with fsync() before it is reported as successful. Keys and values
 * are bounded so the whole live set is kept in memory while the file is open.
 *
 * All operations return ErrorCode; CORE_OK is the only success value.
 * A closed handle makes every operation on it return CORE_INVALID_STATE.
 */

#include <sys/core.h>
#include <sys/string.h>

/* Limits of one key and one value. */
#define DB_KEY_MAX_LENGTH ((usize)64)
#define DB_VALUE_MAX_SIZE ((usize)4096)
/* Maximum number of live entries kept by one store. */
#define DB_MAX_ENTRIES ((usize)64)

/* Opaque handle of one open database. Created by db_open(). */
typedef struct DbHandle *DbHandle;

/* View of one live entry, valid until the next modification or db_close(). */
typedef struct DbEntryView {
    const u8 *key;
    usize key_length;
    const u8 *value;
    usize value_length;
} DbEntryView;

/* Counters and sizes of an open database. */
typedef struct DbInfo {
    usize entry_count;
    u64 live_bytes;
    u64 file_size;
} DbInfo;

/*
 * Opens or creates the store at path. A new empty file is initialized with
 * a header. An invalid header returns CORE_IO_ERROR; a damaged record tail
 * is ignored and repaired by compaction on open.
 */
ErrorCode db_open(const String *path, DbHandle *out_db);

/* Destroys the handle, releasing its memory and closing the file. */
ErrorCode db_close(DbHandle *db);

/*
 * Inserts or replaces key. The record is appended and fsynced before memory
 * is updated, so a failed call leaves the previous value intact.
 */
ErrorCode db_put(DbHandle db, const String *key, Bytes value);

/*
 * Copies the value of key into buffer and stores its real size in *out_size.
 * CORE_NOT_FOUND if key is absent; CORE_OVERFLOW with *out_size set to the
 * required size if buffer is too small.
 */
ErrorCode db_get(DbHandle db, const String *key, Bytes buffer, usize *out_size);

/* Reports whether key is present. */
ErrorCode db_contains(DbHandle db, const String *key, bool *out_present);

/* Removes key by appending a tombstone and syncing. CORE_NOT_FOUND if absent. */
ErrorCode db_delete(DbHandle db, const String *key);

/* Number of live entries. */
ErrorCode db_count(DbHandle db, usize *out_count);

/* Stores entry statistics in *out_info. */
ErrorCode db_info(DbHandle db, DbInfo *out_info);

/*
 * Returns a view of the entry with the given index in slot order. The view
 * stays valid until the next modification or db_close().
 */
ErrorCode db_entry_at(DbHandle db, usize index, DbEntryView *out_entry);

/* Flushes pending file data with fsync(). */
ErrorCode db_flush(DbHandle db);

/*
 * Rewrites only the live entries into a temporary file, fsyncs it, renames
 * it over the store and syncs the parent directory. On failure the original
 * file remains the store.
 */
ErrorCode db_compact(DbHandle db);

#endif
