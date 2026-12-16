/*
 * Runtime test of libdb against DevDoc/SystemLibs/libdb.md.
 * Uses /tmp, present on the host and in the PUNos initramfs.
 */
#define CHECK_TEST_NAME "libdb"
#include "../../testing/check.h"

#include <sys/db.h>
#include <sys/file.h>

#define TEST_DB "/tmp/punos_db_test.db"
#define TEST_DB_TMP "/tmp/punos_db_test.db.tmp"

static String str(const char *text)
{
    String result;

    if (string_from_c_str(text, &result) != CORE_OK) check_fail(250);
    return result;
}

static void remove_test_files(void)
{
    String path = str(TEST_DB);
    String temporary = str(TEST_DB_TMP);

    (void)file_remove(&path);
    (void)file_remove(&temporary);
    (void)string_destroy(&path);
    (void)string_destroy(&temporary);
}

static Bytes text_bytes(const char *text)
{
    usize length = 0;
    while (text[length] != '\0') ++length;
    return (Bytes){ (u8 *)text, length };
}

static void test_open_and_reopen(void)
{
    String path = str(TEST_DB);
    String empty = { (char *)"", 0 };
    DbHandle db = NULL;
    usize count = 99;
    DbInfo info;

    EXPECT(1, db_open(NULL, &db) == CORE_INVALID_ARGUMENT);
    EXPECT(2, db_open(&path, NULL) == CORE_INVALID_ARGUMENT);
    EXPECT(3, db_open(&empty, &db) == CORE_INVALID_ARGUMENT);
    EXPECT(4, db_open(&path, &db) == CORE_OK);
    EXPECT(5, db_count(db, &count) == CORE_OK && count == 0);
    EXPECT(6, db_info(db, &info) == CORE_OK && info.entry_count == 0);
    EXPECT(7, info.file_size >= 16);
    EXPECT(8, db_close(&db) == CORE_OK && db == NULL);
    EXPECT(9, db_close(&db) == CORE_INVALID_ARGUMENT);

    EXPECT(10, db_open(&path, &db) == CORE_OK);
    EXPECT(11, db_count(db, &count) == CORE_OK && count == 0);
    EXPECT(12, db_close(&db) == CORE_OK);
    (void)string_destroy(&path);
}

static void test_put_get(void)
{
    String path = str(TEST_DB);
    String key = str("boot.count");
    String missing = str("missing");
    String long_key = str("01234567890123456789012345678901234567890123456789012345678901234");
    String empty_key = { (char *)"", 0 };
    DbHandle db = NULL;
    u8 buffer[32];
    usize size = 0;
    bool present = false;

    EXPECT(20, db_open(&path, &db) == CORE_OK);
    EXPECT(21, db_put(db, &key, text_bytes("1")) == CORE_OK);
    EXPECT(22, db_contains(db, &key, &present) == CORE_OK && present);
    EXPECT(23, db_get(db, &key, (Bytes){ buffer, sizeof(buffer) }, &size) == CORE_OK &&
                   size == 1 && buffer[0] == '1');
    EXPECT(24, db_get(db, &missing, (Bytes){ buffer, sizeof(buffer) }, &size) ==
                   CORE_NOT_FOUND);
    EXPECT(25, db_get(db, &key, (Bytes){ NULL, 0 }, &size) == CORE_OVERFLOW && size == 1);
    EXPECT(26, db_put(db, &empty_key, text_bytes("x")) == CORE_INVALID_ARGUMENT);
    EXPECT(27, db_put(db, &long_key, text_bytes("x")) == CORE_INVALID_ARGUMENT);
    EXPECT(28, db_put(db, &key, (Bytes){ buffer, DB_VALUE_MAX_SIZE + 1 }) ==
                   CORE_INVALID_ARGUMENT);
    EXPECT(29, db_put(NULL, &key, text_bytes("x")) == CORE_INVALID_ARGUMENT);
    EXPECT(30, db_put(db, &key, text_bytes("42")) == CORE_OK);
    EXPECT(31, db_get(db, &key, (Bytes){ buffer, sizeof(buffer) }, &size) == CORE_OK &&
                   size == 2 && buffer[0] == '4' && buffer[1] == '2');
    EXPECT(32, db_close(&db) == CORE_OK);

    EXPECT(33, db_open(&path, &db) == CORE_OK);
    EXPECT(34, db_get(db, &key, (Bytes){ buffer, sizeof(buffer) }, &size) == CORE_OK &&
                   size == 2 && buffer[0] == '4' && buffer[1] == '2');
    EXPECT(35, db_close(&db) == CORE_OK);
    (void)string_destroy(&path);
    (void)string_destroy(&key);
    (void)string_destroy(&missing);
    (void)string_destroy(&long_key);
}

static void test_entries_and_delete(void)
{
    String path = str(TEST_DB);
    String alpha = str("alpha");
    String beta = str("beta");
    String gamma = str("gamma");
    DbHandle db = NULL;
    usize count = 0;
    DbEntryView entry;
    bool present = true;

    EXPECT(40, db_open(&path, &db) == CORE_OK);
    EXPECT(41, db_put(db, &alpha, text_bytes("one")) == CORE_OK);
    EXPECT(42, db_put(db, &beta, text_bytes("two")) == CORE_OK);
    EXPECT(43, db_put(db, &gamma, text_bytes("three")) == CORE_OK);
    EXPECT(44, db_count(db, &count) == CORE_OK && count == 4);
    EXPECT(45, db_entry_at(db, 0, &entry) == CORE_OK && entry.key_length == 10);
    EXPECT(46, db_entry_at(db, 4, &entry) == CORE_NOT_FOUND);
    EXPECT(47, db_entry_at(db, 0, NULL) == CORE_INVALID_ARGUMENT);
    EXPECT(48, db_delete(db, &beta) == CORE_OK);
    EXPECT(49, db_delete(db, &beta) == CORE_NOT_FOUND);
    EXPECT(50, db_contains(db, &beta, &present) == CORE_OK && !present);
    EXPECT(51, db_count(db, &count) == CORE_OK && count == 3);
    EXPECT(52, db_close(&db) == CORE_OK);

    EXPECT(53, db_open(&path, &db) == CORE_OK);
    EXPECT(54, db_count(db, &count) == CORE_OK && count == 3);
    EXPECT(55, db_contains(db, &alpha, &present) == CORE_OK && present);
    EXPECT(56, db_close(&db) == CORE_OK);
    (void)string_destroy(&path);
    (void)string_destroy(&alpha);
    (void)string_destroy(&beta);
    (void)string_destroy(&gamma);
}

static void test_compaction(void)
{
    String path = str(TEST_DB);
    DbHandle db = NULL;
    usize count = 0;
    DbInfo before;
    DbInfo after;
    char key_text[32];
    char value_text[64];
    bool present = false;

    EXPECT(60, db_open(&path, &db) == CORE_OK);
    for (u32 i = 0; i < 20; ++i) {
        usize at = 0;
        key_text[at++] = 'k';
        key_text[at++] = (char)('0' + (i / 10) % 10);
        key_text[at++] = (char)('0' + i % 10);
        key_text[at] = '\0';
        for (usize j = 0; j < 48; ++j) value_text[j] = (char)('a' + (i + j) % 26);
        String key = { key_text, at };
        EXPECT(61, db_put(db, &key, (Bytes){ (u8 *)value_text, 48 }) == CORE_OK);
    }
    for (u32 i = 0; i < 18; ++i) {
        usize at = 0;
        key_text[at++] = 'k';
        key_text[at++] = (char)('0' + (i / 10) % 10);
        key_text[at++] = (char)('0' + i % 10);
        String key = { key_text, at };
        EXPECT(62, db_delete(db, &key) == CORE_OK);
    }
    EXPECT(63, db_info(db, &before) == CORE_OK && before.file_size > before.live_bytes);
    EXPECT(64, db_compact(db) == CORE_OK);
    EXPECT(65, db_info(db, &after) == CORE_OK && after.file_size == after.live_bytes);
    EXPECT(66, db_count(db, &count) == CORE_OK && count == 5);
    EXPECT(67, db_close(&db) == CORE_OK);

    EXPECT(68, db_open(&path, &db) == CORE_OK);
    EXPECT(69, db_count(db, &count) == CORE_OK && count == 5);
    {
        String first = str("k00");
        String last = str("k19");

        EXPECT(70, db_contains(db, &first, &present) == CORE_OK && !present);
        EXPECT(71, db_contains(db, &last, &present) == CORE_OK && present);
        (void)string_destroy(&first);
        (void)string_destroy(&last);
    }
    EXPECT(72, db_close(&db) == CORE_OK);
    (void)string_destroy(&path);
}

static void test_damaged_tail(void)
{
    String path = str(TEST_DB);
    FileHandle file = NULL;
    DbHandle db = NULL;
    usize count = 0;
    bool present = false;
    String alpha = str("alpha");

    EXPECT(80, file_open(&path, FILE_OPEN_MODE_APPEND_CREATE,
                         FILE_DEFAULT_PERMISSIONS, &file) == CORE_OK);
    EXPECT(81, file_write_all(file, text_bytes("garbage")) == CORE_OK);
    EXPECT(82, file_close(&file) == CORE_OK);

    EXPECT(83, db_open(&path, &db) == CORE_OK);
    EXPECT(84, db_count(db, &count) == CORE_OK && count == 5);
    EXPECT(85, db_contains(db, &alpha, &present) == CORE_OK && present);
    {
        String added = str("after.damage");

        EXPECT(86, db_put(db, &added, text_bytes("ok")) == CORE_OK);
        (void)string_destroy(&added);
    }
    EXPECT(87, db_close(&db) == CORE_OK);

    EXPECT(88, db_open(&path, &db) == CORE_OK);
    EXPECT(89, db_count(db, &count) == CORE_OK && count == 6);
    EXPECT(90, db_close(&db) == CORE_OK);
    (void)string_destroy(&path);
    (void)string_destroy(&alpha);
}

static void test_large_and_empty_values(void)
{
    String path = str(TEST_DB);
    DbHandle db = NULL;
    String empty_key = str("empty");
    String large_key = str("large");
    u8 large[DB_VALUE_MAX_SIZE];
    u8 readback[DB_VALUE_MAX_SIZE];
    usize size = 0;

    for (usize i = 0; i < sizeof(large); ++i) large[i] = (u8)(i * 7u + 3u);
    EXPECT(100, db_open(&path, &db) == CORE_OK);
    EXPECT(101, db_put(db, &empty_key, (Bytes){ NULL, 0 }) == CORE_OK);
    EXPECT(102, db_get(db, &empty_key, (Bytes){ NULL, 0 }, &size) == CORE_OK && size == 0);
    EXPECT(103, db_put(db, &large_key, (Bytes){ large, sizeof(large) }) == CORE_OK);
    EXPECT(104, db_get(db, &large_key, (Bytes){ readback, sizeof(readback) }, &size) ==
                    CORE_OK && size == sizeof(large));
    {
        bool same = true;
        for (usize i = 0; i < sizeof(large); ++i)
            if (readback[i] != large[i]) same = false;
        EXPECT(105, same);
    }
    EXPECT(106, db_flush(db) == CORE_OK);
    EXPECT(107, db_flush(NULL) == CORE_INVALID_ARGUMENT);
    EXPECT(108, db_close(&db) == CORE_OK);
    (void)string_destroy(&path);
    (void)string_destroy(&empty_key);
    (void)string_destroy(&large_key);
}

int main(void)
{
    remove_test_files();
    test_open_and_reopen();
    test_put_get();
    test_entries_and_delete();
    test_compaction();
    test_damaged_tail();
    test_large_and_empty_values();
    remove_test_files();
    check_passed();
    return 0;
}
