#include <sys/db.h>

#include <sys/file.h>
#include <sys/memory.h>

#include <punos/syscall/constants.h>
#include <punos/syscall/syscall.h>

#define DB_MAGIC "PUNSDB01"
#define DB_MAGIC_SIZE ((usize)8)
#define DB_HEADER_SIZE ((usize)16)
#define DB_RECORD_HEADER_SIZE ((usize)16)
#define DB_RECORD_MAGIC ((u32)0x50444252u) /* "PDBR" in little endian */
#define DB_FORMAT_VERSION ((u32)1)
#define DB_KIND_PUT ((u16)1)
#define DB_KIND_DELETE ((u16)2)
#define DB_COMPACT_MIN_FILE ((u64)65536)
#define DB_COMPACT_SLACK ((u64)1024)

typedef struct DbSlot {
    bool used;
    u8 key[DB_KEY_MAX_LENGTH];
    usize key_length;
    u8 *value;
    usize value_length;
} DbSlot;

struct DbHandle {
    MemoryBlock handle_block;
    FileHandle file;
    String path;
    DbSlot slots[DB_MAX_ENTRIES];
    usize count;
    u64 file_size;
    u64 live_bytes;
};

static void bytes_copy(u8 *target, const u8 *source, usize size)
{
    for (usize i = 0; i < size; ++i) target[i] = source[i];
}

static bool bytes_equal(const u8 *left, const u8 *right, usize size)
{
    for (usize i = 0; i < size; ++i)
        if (left[i] != right[i]) return false;
    return true;
}

static void put_u16(u8 *target, u16 value)
{
    target[0] = (u8)(value & 0xffu);
    target[1] = (u8)((value >> 8) & 0xffu);
}

static u16 get_u16(const u8 *source)
{
    return (u16)((u16)source[0] | ((u16)source[1] << 8));
}

static void put_u32(u8 *target, u32 value)
{
    target[0] = (u8)(value & 0xffu);
    target[1] = (u8)((value >> 8) & 0xffu);
    target[2] = (u8)((value >> 16) & 0xffu);
    target[3] = (u8)((value >> 24) & 0xffu);
}

static u32 get_u32(const u8 *source)
{
    return (u32)source[0] | ((u32)source[1] << 8) |
           ((u32)source[2] << 16) | ((u32)source[3] << 24);
}

static u32 crc32_update(u32 crc, const u8 *data, usize size)
{
    for (usize i = 0; i < size; ++i) {
        crc ^= data[i];
        for (usize bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320u & (u32)-(i32)(crc & 1u));
    }
    return crc;
}

static u32 record_crc(const u8 *header, const u8 *key, usize key_length,
                      const u8 *value, usize value_length)
{
    u32 crc = 0xffffffffu;
    /* header[0..4) is the fixed magic and [12..16) is the CRC itself, so
     * bytes [4..12) (kind, key length, value length) are covered. */
    crc = crc32_update(crc, header + 4, 8);
    crc = crc32_update(crc, key, key_length);
    crc = crc32_update(crc, value, value_length);
    return ~crc;
}

static bool valid_key(const String *key)
{
    return key != NULL && key->data != NULL &&
           key->length >= 1 && key->length <= DB_KEY_MAX_LENGTH;
}

static ErrorCode read_exact(FileHandle file, u8 *buffer, usize size, usize *out_read)
{
    usize total = 0;
    while (total < size) {
        usize got = 0;
        ErrorCode error = file_read(file, (Bytes){ buffer + total, size - total }, &got);
        if (error != CORE_OK) return error;
        if (got == 0) break;
        total += got;
    }
    *out_read = total;
    return CORE_OK;
}

static ErrorCode write_all(FileHandle file, const u8 *data, usize size)
{
    return file_write_all(file, (Bytes){ (u8 *)data, size });
}

static usize encode_record(u8 *out, u16 kind, const u8 *key, usize key_length,
                           const u8 *value, usize value_length)
{
    put_u32(out, DB_RECORD_MAGIC);
    put_u16(out + 4, kind);
    put_u16(out + 6, (u16)key_length);
    put_u32(out + 8, (u32)value_length);
    bytes_copy(out + DB_RECORD_HEADER_SIZE, key, key_length);
    if (value_length != 0)
        bytes_copy(out + DB_RECORD_HEADER_SIZE + key_length, value, value_length);
    put_u32(out + 12, record_crc(out, key, key_length, value, value_length));
    return DB_RECORD_HEADER_SIZE + key_length + value_length;
}

static void encode_header(u8 *out)
{
    bytes_copy(out, (const u8 *)DB_MAGIC, DB_MAGIC_SIZE);
    put_u32(out + 8, DB_FORMAT_VERSION);
    put_u32(out + 12, (u32)DB_HEADER_SIZE);
}

static usize live_record_size(usize key_length, usize value_length)
{
    return DB_RECORD_HEADER_SIZE + key_length + value_length;
}

static void release_slot(DbSlot *slot)
{
    if (slot->value != NULL) {
        MemoryBlock block = { slot->value, slot->value_length };
        (void)memory_free(&block);
    }
    slot->value = NULL;
    slot->value_length = 0;
    slot->key_length = 0;
    slot->used = false;
}

static DbSlot *find_slot(DbHandle db, const u8 *key, usize key_length)
{
    for (usize i = 0; i < DB_MAX_ENTRIES; ++i) {
        DbSlot *slot = &db->slots[i];
        if (slot->used && slot->key_length == key_length &&
            bytes_equal(slot->key, key, key_length))
            return slot;
    }
    return NULL;
}

static DbSlot *free_slot(DbHandle db)
{
    for (usize i = 0; i < DB_MAX_ENTRIES; ++i)
        if (!db->slots[i].used) return &db->slots[i];
    return NULL;
}

/* Takes ownership of value (allocated with memory_allocate, or NULL for 0). */
static ErrorCode apply_put(DbHandle db, const u8 *key, usize key_length,
                           u8 *value, usize value_length)
{
    DbSlot *slot = find_slot(db, key, key_length);
    if (slot == NULL) {
        slot = free_slot(db);
        if (slot == NULL) return CORE_OUT_OF_MEMORY;
        slot->used = true;
        bytes_copy(slot->key, key, key_length);
        slot->key_length = key_length;
        slot->value = NULL;
        slot->value_length = 0;
        ++db->count;
    } else {
        if (slot->value != NULL) {
            MemoryBlock old = { slot->value, slot->value_length };
            (void)memory_free(&old);
        }
    }
    slot->value = value;
    slot->value_length = value_length;
    return CORE_OK;
}

static void apply_delete(DbHandle db, const u8 *key, usize key_length)
{
    DbSlot *slot = find_slot(db, key, key_length);
    if (slot == NULL) return;
    release_slot(slot);
    if (db->count > 0) --db->count;
}

static u64 compute_live_bytes(DbHandle db)
{
    u64 total = DB_HEADER_SIZE;
    for (usize i = 0; i < DB_MAX_ENTRIES; ++i) {
        if (!db->slots[i].used) continue;
        total += live_record_size(db->slots[i].key_length, db->slots[i].value_length);
    }
    return total;
}

static ErrorCode sync_parent_directory(const String *path)
{
    usize slash = path->length;
    while (slash > 0 && path->data[slash - 1] != '/') --slash;
    usize length = slash > 1 ? slash - 1 : (slash == 1 ? 1 : 1);
    const char *text = slash > 0 ? path->data : ".";
    if (slash == 0) length = 1;
    MemoryBlock block;
    ErrorCode error = memory_allocate(length + 1, &block);
    if (error != CORE_OK) return error;
    bytes_copy(block.data, (const u8 *)text, length);
    block.data[length] = '\0';
    i32 fd = open((const char *)block.data, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);
    if (fd >= 0) {
        if (fsync(fd) != 0) error = CORE_IO_ERROR;
        (void)close(fd);
    } else {
        error = CORE_IO_ERROR;
    }
    (void)memory_free(&block);
    return error;
}

static ErrorCode append_record(DbHandle db, u16 kind, const u8 *key,
                               usize key_length, const u8 *value,
                               usize value_length, u64 *out_new_size)
{
    usize record_size = live_record_size(key_length, value_length);
    MemoryBlock block;
    ErrorCode error = memory_allocate(record_size, &block);
    if (error != CORE_OK) return error;
    (void)encode_record(block.data, kind, key, key_length, value, value_length);
    u64 position = 0;
    error = file_seek(db->file, 0, FILE_SEEK_ORIGIN_END, &position);
    if (error == CORE_OK) error = write_all(db->file, block.data, record_size);
    if (error == CORE_OK) error = file_flush(db->file);
    (void)memory_free(&block);
    if (error != CORE_OK) return error;
    *out_new_size = position + (u64)record_size;
    return CORE_OK;
}

static ErrorCode load_record_value(FileHandle file, usize value_length, u8 **out_value)
{
    if (value_length == 0) {
        *out_value = NULL;
        return CORE_OK;
    }
    MemoryBlock block;
    ErrorCode error = memory_allocate(value_length, &block);
    if (error != CORE_OK) return error;
    usize got = 0;
    error = read_exact(file, block.data, value_length, &got);
    if (error != CORE_OK || got != value_length) {
        (void)memory_free(&block);
        return error != CORE_OK ? error : CORE_IO_ERROR;
    }
    *out_value = block.data;
    return CORE_OK;
}

static ErrorCode scan_file(DbHandle db, bool *out_damaged)
{
    u8 header[DB_HEADER_SIZE];
    usize got = 0;
    ErrorCode error = read_exact(db->file, header, DB_HEADER_SIZE, &got);
    if (error != CORE_OK) return error;
    if (got != DB_HEADER_SIZE ||
        !bytes_equal(header, (const u8 *)DB_MAGIC, DB_MAGIC_SIZE) ||
        get_u32(header + 8) != DB_FORMAT_VERSION ||
        get_u32(header + 12) != (u32)DB_HEADER_SIZE)
        return CORE_IO_ERROR;

    for (;;) {
        u8 record[DB_RECORD_HEADER_SIZE];
        got = 0;
        error = read_exact(db->file, record, DB_RECORD_HEADER_SIZE, &got);
        if (error != CORE_OK) return error;
        if (got == 0) break;
        if (got != DB_RECORD_HEADER_SIZE ||
            get_u32(record) != DB_RECORD_MAGIC) {
            *out_damaged = true;
            break;
        }
        u16 kind = get_u16(record + 4);
        usize key_length = get_u16(record + 6);
        usize value_length = (usize)get_u32(record + 8);
        if ((kind != DB_KIND_PUT && kind != DB_KIND_DELETE) ||
            key_length < 1 || key_length > DB_KEY_MAX_LENGTH ||
            value_length > DB_VALUE_MAX_SIZE ||
            (kind == DB_KIND_DELETE && value_length != 0)) {
            *out_damaged = true;
            break;
        }
        u8 key[DB_KEY_MAX_LENGTH];
        usize key_got = 0;
        error = read_exact(db->file, key, key_length, &key_got);
        if (error != CORE_OK) return error;
        if (key_got != key_length) {
            *out_damaged = true;
            break;
        }
        u8 *value = NULL;
        error = load_record_value(db->file, value_length, &value);
        if (error != CORE_OK) {
            if (error == CORE_IO_ERROR) {
                *out_damaged = true;
                break;
            }
            return error;
        }
        u32 expected = get_u32(record + 12);
        u32 actual = record_crc(record, key, key_length, value, value_length);
        if (actual != expected) {
            if (value != NULL) {
                MemoryBlock block = { value, value_length };
                (void)memory_free(&block);
            }
            *out_damaged = true;
            break;
        }
        if (kind == DB_KIND_PUT) {
            error = apply_put(db, key, key_length, value, value_length);
            if (error != CORE_OK) {
                if (value != NULL) {
                    MemoryBlock block = { value, value_length };
                    (void)memory_free(&block);
                }
                return error;
            }
        } else {
            apply_delete(db, key, key_length);
        }
    }
    return CORE_OK;
}

ErrorCode db_open(const String *path, DbHandle *out_db)
{
    if (path == NULL || path->data == NULL || path->length == 0 || out_db == NULL)
        return CORE_INVALID_ARGUMENT;

    MemoryBlock block;
    ErrorCode error = memory_allocate(sizeof(struct DbHandle), &block);
    if (error != CORE_OK) return error;
    DbHandle db = (DbHandle)block.data;
    *db = (struct DbHandle){ .handle_block = block };
    error = string_copy(path, &db->path);
    if (error != CORE_OK) {
        (void)memory_free(&block);
        return error;
    }
    error = file_open(&db->path, FILE_OPEN_MODE_READ_WRITE_CREATE,
                      FILE_DEFAULT_PERMISSIONS, &db->file);
    if (error != CORE_OK) {
        (void)string_destroy(&db->path);
        (void)memory_free(&block);
        return error;
    }
    FileInfo info;
    error = file_info(db->file, &info);
    if (error == CORE_OK && info.size == 0) {
        u8 header[DB_HEADER_SIZE];
        encode_header(header);
        error = write_all(db->file, header, sizeof(header));
        if (error == CORE_OK) error = file_flush(db->file);
        if (error == CORE_OK) error = sync_parent_directory(&db->path);
    } else if (error == CORE_OK) {
        bool damaged = false;
        error = scan_file(db, &damaged);
        if (error == CORE_OK && damaged) {
            error = db_compact(db);
        }
    }
    if (error == CORE_OK) {
        u64 position = 0;
        error = file_seek(db->file, 0, FILE_SEEK_ORIGIN_END, &position);
        if (error == CORE_OK) db->file_size = position;
    }
    if (error == CORE_OK) {
        db->live_bytes = compute_live_bytes(db);
    }
    if (error != CORE_OK) {
        (void)file_close(&db->file);
        (void)string_destroy(&db->path);
        (void)memory_free(&block);
        return error;
    }
    *out_db = db;
    return CORE_OK;
}

ErrorCode db_close(DbHandle *db)
{
    if (db == NULL || *db == NULL) return CORE_INVALID_ARGUMENT;
    DbHandle handle = *db;
    ErrorCode result = CORE_OK;
    for (usize i = 0; i < DB_MAX_ENTRIES; ++i)
        if (handle->slots[i].used) release_slot(&handle->slots[i]);
    ErrorCode error = file_close(&handle->file);
    if (error != CORE_OK && result == CORE_OK) result = error;
    error = string_destroy(&handle->path);
    if (error != CORE_OK && result == CORE_OK) result = error;
    MemoryBlock block = handle->handle_block;
    *db = NULL;
    (void)memory_free(&block);
    return result;
}

ErrorCode db_put(DbHandle db, const String *key, Bytes value)
{
    if (db == NULL || !valid_key(key) || value.size > DB_VALUE_MAX_SIZE ||
        (value.size != 0 && value.data == NULL))
        return CORE_INVALID_ARGUMENT;
    DbSlot *existing = find_slot(db, (const u8 *)key->data, key->length);
    if (existing == NULL && free_slot(db) == NULL) return CORE_OUT_OF_MEMORY;

    u8 *copy = NULL;
    if (value.size != 0) {
        MemoryBlock block;
        ErrorCode error = memory_allocate(value.size, &block);
        if (error != CORE_OK) return error;
        bytes_copy(block.data, value.data, value.size);
        copy = block.data;
    }
    u64 new_size = 0;
    ErrorCode error = append_record(db, DB_KIND_PUT, (const u8 *)key->data,
                                    key->length, copy, value.size, &new_size);
    if (error != CORE_OK) {
        if (copy != NULL) {
            MemoryBlock block = { copy, value.size };
            (void)memory_free(&block);
        }
        return error;
    }
    error = apply_put(db, (const u8 *)key->data, key->length, copy, value.size);
    if (error != CORE_OK) return error;
    db->file_size = new_size;
    db->live_bytes = compute_live_bytes(db);
    if (db->file_size > DB_COMPACT_MIN_FILE &&
        db->file_size > db->live_bytes * 2 + DB_COMPACT_SLACK)
        (void)db_compact(db);
    return CORE_OK;
}

ErrorCode db_get(DbHandle db, const String *key, Bytes buffer, usize *out_size)
{
    if (db == NULL || !valid_key(key) || out_size == NULL ||
        (buffer.size != 0 && buffer.data == NULL))
        return CORE_INVALID_ARGUMENT;
    DbSlot *slot = find_slot(db, (const u8 *)key->data, key->length);
    if (slot == NULL) return CORE_NOT_FOUND;
    *out_size = slot->value_length;
    if (buffer.size < slot->value_length) return CORE_OVERFLOW;
    if (slot->value_length != 0)
        bytes_copy(buffer.data, slot->value, slot->value_length);
    return CORE_OK;
}

ErrorCode db_contains(DbHandle db, const String *key, bool *out_present)
{
    if (db == NULL || !valid_key(key) || out_present == NULL)
        return CORE_INVALID_ARGUMENT;
    *out_present = find_slot(db, (const u8 *)key->data, key->length) != NULL;
    return CORE_OK;
}

ErrorCode db_delete(DbHandle db, const String *key)
{
    if (db == NULL || !valid_key(key)) return CORE_INVALID_ARGUMENT;
    if (find_slot(db, (const u8 *)key->data, key->length) == NULL)
        return CORE_NOT_FOUND;
    u64 new_size = 0;
    ErrorCode error = append_record(db, DB_KIND_DELETE, (const u8 *)key->data,
                                    key->length, NULL, 0, &new_size);
    if (error != CORE_OK) return error;
    apply_delete(db, (const u8 *)key->data, key->length);
    db->file_size = new_size;
    db->live_bytes = compute_live_bytes(db);
    return CORE_OK;
}

ErrorCode db_count(DbHandle db, usize *out_count)
{
    if (db == NULL || out_count == NULL) return CORE_INVALID_ARGUMENT;
    *out_count = db->count;
    return CORE_OK;
}

ErrorCode db_info(DbHandle db, DbInfo *out_info)
{
    if (db == NULL || out_info == NULL) return CORE_INVALID_ARGUMENT;
    out_info->entry_count = db->count;
    out_info->live_bytes = db->live_bytes;
    out_info->file_size = db->file_size;
    return CORE_OK;
}

ErrorCode db_entry_at(DbHandle db, usize index, DbEntryView *out_entry)
{
    if (db == NULL || out_entry == NULL) return CORE_INVALID_ARGUMENT;
    usize seen = 0;
    for (usize i = 0; i < DB_MAX_ENTRIES; ++i) {
        DbSlot *slot = &db->slots[i];
        if (!slot->used) continue;
        if (seen == index) {
            out_entry->key = slot->key;
            out_entry->key_length = slot->key_length;
            out_entry->value = slot->value;
            out_entry->value_length = slot->value_length;
            return CORE_OK;
        }
        ++seen;
    }
    return CORE_NOT_FOUND;
}

ErrorCode db_flush(DbHandle db)
{
    if (db == NULL) return CORE_INVALID_ARGUMENT;
    return file_flush(db->file);
}

ErrorCode db_compact(DbHandle db)
{
    if (db == NULL) return CORE_INVALID_ARGUMENT;
    String suffix;
    ErrorCode error = string_from_c_str(".tmp", &suffix);
    if (error != CORE_OK) return error;
    String temporary;
    error = string_concat(&db->path, &suffix, &temporary);
    (void)string_destroy(&suffix);
    if (error != CORE_OK) return error;

    FileHandle out = NULL;
    error = file_open(&temporary, FILE_OPEN_MODE_WRITE_TRUNCATE,
                      FILE_DEFAULT_PERMISSIONS, &out);
    u8 header[DB_HEADER_SIZE];
    encode_header(header);
    if (error == CORE_OK) error = write_all(out, header, sizeof(header));
    for (usize i = 0; error == CORE_OK && i < DB_MAX_ENTRIES; ++i) {
        DbSlot *slot = &db->slots[i];
        if (!slot->used) continue;
        usize record_size = live_record_size(slot->key_length, slot->value_length);
        MemoryBlock block;
        error = memory_allocate(record_size, &block);
        if (error != CORE_OK) break;
        (void)encode_record(block.data, DB_KIND_PUT, slot->key, slot->key_length,
                            slot->value, slot->value_length);
        error = write_all(out, block.data, record_size);
        (void)memory_free(&block);
    }
    if (error == CORE_OK) error = file_flush(out);
    ErrorCode close_error = file_close(&out);
    if (error == CORE_OK) error = close_error;
    if (error == CORE_OK) error = file_rename(&temporary, &db->path);
    if (error != CORE_OK) {
        (void)file_remove(&temporary);
        (void)string_destroy(&temporary);
        return error;
    }
    FileHandle reopened = NULL;
    error = file_open(&db->path, FILE_OPEN_MODE_READ_WRITE_CREATE,
                      FILE_DEFAULT_PERMISSIONS, &reopened);
    if (error == CORE_OK) {
        (void)file_close(&db->file);
        db->file = reopened;
        u64 position = 0;
        error = file_seek(db->file, 0, FILE_SEEK_ORIGIN_END, &position);
        if (error == CORE_OK) {
            db->file_size = position;
            db->live_bytes = compute_live_bytes(db);
        }
    }
    ErrorCode sync_error = sync_parent_directory(&db->path);
    if (error == CORE_OK) error = sync_error;
    (void)string_destroy(&temporary);
    return error;
}
