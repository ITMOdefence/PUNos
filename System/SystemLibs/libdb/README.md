# libdb

Persistent key/value store (`sys/db`) built on [libfile](../libfile/README.md).

The store is one append-only file of CRC32-checked records. Keys are up to 64
bytes and values up to 4096 bytes; at most 64 entries live in one store. Every
successful write is appended and fsynced before the in-memory index changes, so
a crash never exposes a value that was not stored. A damaged or truncated tail
is ignored and repaired by compaction on the next open. Compaction writes only
live entries to `<path>.tmp`, fsyncs it, renames it over the store and fsyncs
the parent directory.

## Build and test

From the repository root:

```bash
make -C System/SystemLibs/libdb check
```

The runtime test creates `/tmp/punos_db_test.db` and covers create/reopen,
insert/overwrite, delete, iteration, compaction, damaged-tail repair, zero-size
values, the 4096-byte value limit and buffer-too-small reporting.

## Usage

```c
#include <sys/db.h>

DbHandle db = NULL;
String path;

string_from_c_str("/data/punos/system.db", &path);
if (db_open(&path, &db) == CORE_OK) {
    String key = { (char *)"boot.count", 10 };
    db_put(db, &key, (Bytes){ (u8 *)"1", 1 });
    db_close(&db);
}
string_destroy(&path);
```

Link order:

```text
crt0.o <objects> libpunos_db.a libpunos_file.a libpunos_str.a
libpunos_mem.a libpunos_core.a libpunos_crt.a libpunos_syscall.a
```

## On-disk format

- Header (16 bytes): `PUNSDB01`, format version 1, header size 16.
- Record (16-byte header + key + value): magic `PDBR`, kind (put/delete),
  key length, value length, CRC32 over the variable header, key and value.
- Records are applied in order; the last record for a key wins and a delete
  record removes it. Deleted records are reclaimed by `db_compact()`.

## Implementation decisions

- **Bounded live set.** The whole live set fits in memory (64 x 4096 bytes),
  which keeps lookup allocation-free and the on-disk format simple. A larger
  store would need a real index and a different contract.
- **fsync per write.** The panel writes rarely (boot counter, settings), so the
  cost is irrelevant and the persistence guarantee is simple to state.
- **CRC protects the variable part.** The record magic is fixed and checked
  separately; the CRC covers kind, lengths, key and value.
- **Damaged tail is recoverable, damaged header is not.** A bad header returns
  `CORE_IO_ERROR` instead of silently discarding a store the caller may still
  want to inspect. A bad tail is necessarily the result of an interrupted
  append and is dropped by compaction.
- **Compaction is explicit plus best-effort automatic.** `db_put()` compacts
  when the file is over 64 KiB and more than half garbage; a failed automatic
  compaction does not fail the write, because the record is already durable.
