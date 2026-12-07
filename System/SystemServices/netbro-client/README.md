# NetBro client for PUNos

One `netbro-client` process bridges a local Brouk (`msgserv`) to a NetBro game
session. It subscribes to `netbro.commands` and publishes server replies to
`netbro.updates`. Each topic payload is one UTF-8 JSON object. The client runs
as a static x86-64 ELF using the PUNos CRT and syscall wrappers.

## Run on Linux x86-64 or inside PUNos

```sh
make -C System/SystemServices/netbro-client check
# Launch with PUNOS_MSG_SECRET from msgserv's generated environment.
System/SystemServices/netbro-client/build/netbro-client 127.0.0.1 8080
```

The arguments are the server's numeric IPv4 address, TCP port and optional
Brouk socket path (default `/run/punos/msgserv.sock`). The server endpoint is
`ws://ADDRESS:PORT/`. This implements the plain WebSocket transport in
[NetBro's current server](https://github.com/ITMOdefence/NetBro/tree/main/src).
For a server on the QEMU host, use `10.0.2.2` in the guest.

## Configure Brouk

Build [Brouk](https://github.com/ITMOdefence/brouk/tree/bbd12921e29530b33b71d8335452588a84838d69)
against its own pinned PUNos checkout (`make vendor`). In its
`config/applications.json`, include entries for `netbro-client` and the
application that uses the bridge. In its `config/messaging.json`, grant the
following rights, replacing `game` with that application's registered ID.

```json
{
  "applications": {
    "netbro-client": {
      "subscribe_topics": ["netbro.commands"],
      "publish_topics": ["netbro.updates"]
    },
    "game": {
      "publish_topics": ["netbro.commands"],
      "subscribe_topics": ["netbro.updates"]
    }
  }
}
```

Run `make` in Brouk. Its generator writes a different credential for each
application in `build/generated/environment.json`. The bridge binds to
Brouk as `netbro-client`. The game binds with its own credential.
The session invite is issued by NetBro and travels in the game's `join` command.

Building the PUNos initramfs includes the static client at
`/punos/bin/netbro-client`. It needs a running `msgserv`, an application
credential in `PUNOS_MSG_SECRET`, and an IPv4 connection to NetBro. Launch and
credential delivery should be configured with the production service and
application registry when Brouk is integrated into PUNos. The current Brouk
checkout is sufficient for the Linux integration test below.

## Exchange commands and updates

Subscribe to `netbro.updates` first. Publish a join to `netbro.commands` and
wait for the snapshot before sending mutations. If Brouk reports zero
recipients, the client has yet to subscribe. Each command needs its own
`request_id`. These are three separate publications.

```jsonl
{"type":"join","request_id":"r1","invite":"demo-invite"}
{"type":"upsert_marker","request_id":"r2","marker":{"marker_id":"M7","kind":"note","x":4,"y":9}}
{"type":"delete_marker","request_id":"r3","marker_id":"M7"}
```

Apply each snapshot as a complete replacement. With the new NetBro backend,
a server restart returns the persisted markers and revision. Apply subsequent
`marker_upserted` and `marker_deleted` events in revision order. The sender receives its
`request_id` in the event. Errors are published on the same updates topic.
The client suppresses duplicate revisions, repeats the last confirmed join
on a gap or disconnect and waits for a new snapshot. Only joins are replayed.
If a mutation loses its acknowledgement, use the next snapshot to decide
whether another request is needed. The game owns its persistent local copy.

A command can carry up to 4096 bytes. Snapshots can carry up to 41472 bytes.
During recovery a new command receives `sync_pending`. NetBro returns
`backend_unavailable` when the server-side msgserv or storage application
cannot accept a command. A `delivery_unknown` response means a write may have
committed before its reply was lost. Rejoin and inspect the snapshot before
retrying that write. These errors carry the original request ID.

## Verify with both brokers

On Linux x86-64, use a NetBro checkout on `main` and a Brouk checkout
with `make vendor` completed. Python 3 and a C toolchain are required.

```sh
make -C System/SystemServices/netbro-client check
python3 System/SystemServices/netbro-client/tests/integration.py \
    --client System/SystemServices/netbro-client/build/netbro-client \
    --netbro /path/to/NetBro --brouk /path/to/brouk
```

The test builds both brokers, starts NetBro's SQLite-backed test peer and
launches two client processes with separate local Brouk sockets. It checks
sender acknowledgements, broadcast, deletion, broker errors, duplicate
suppression, recovery after a skipped revision, recovery from an uncertain
write and persistence across a NetBro restart.
