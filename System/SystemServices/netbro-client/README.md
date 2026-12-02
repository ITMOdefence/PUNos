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
[NetBro's server branch](https://github.com/ITMOdefence/NetBro/tree/cfe6e018d28387d5048ba9ffc0401544a5f84c31/src).
For a server on the QEMU host, use `10.0.2.2` in the guest.

## Configure Brouk and build a client image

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

After building the PUNos kernel, run these commands from the PUNos root on the build host.

```sh
BROUK=/absolute/path/to/brouk
config=$(mktemp)
python3 - "$BROUK/build/generated/environment.json" > "$config" <<'PY'
import json, sys
with open(sys.argv[1]) as source:
    credential = json.load(source)["netbro-client"]
print("10.0.2.2", 8080, credential, sep="\n")
PY
PUNOS_MSGSERV="$BROUK/build/msgserv" PUNOS_NETBRO_CONFIG="$config" \
    ./System/scripts/build-initramfs.sh
rm "$config"
./System/scripts/run-qemu-initramfs.sh --netbro
```

This produces `System/images/punos-netbro-initramfs.cpio.gz`. The guest starts
Brouk and the client with DHCP on the QEMU user network. The regular image
also includes the client executable at `/punos/bin/netbro-client`. The game
application supplies the first join. The two-client test below provides an
example application for use on the Linux host.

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

Apply each snapshot as a complete replacement, including an empty snapshot
after a server restart. Apply subsequent `marker_upserted` and
`marker_deleted` events in revision order. The sender receives its
`request_id` in the event. Errors are published on the same updates topic.
The client suppresses duplicate revisions, repeats the last confirmed join
on a gap or disconnect and waits for a new snapshot. Only joins are replayed.
If a mutation loses its acknowledgement, use the next snapshot to decide
whether another request is needed. The game owns its persistent local copy.

A command can carry up to 4096 bytes. Snapshots can carry up to 41472 bytes.
During recovery a new command receives `sync_pending`. A failed mutation send
can return `delivery_unknown`. Both errors carry the original request ID.

## Verify with both brokers

On Linux x86-64, use a NetBro checkout on `feat/netbro-server` and a Brouk
checkout with `make vendor` completed. Python 3 and a C toolchain are required.

```sh
make -C System/SystemServices/netbro-client check
python3 System/SystemServices/netbro-client/tests/integration.py \
    --client System/SystemServices/netbro-client/build/netbro-client \
    --netbro /path/to/NetBro --brouk /path/to/brouk
```

The test builds both brokers and launches two client processes with separate
local Brouk sockets. It checks sender acknowledgements, broadcast, deletion,
broker errors, duplicate suppression, snapshot recovery after a skipped
revision and reconnection after the in-memory server restarts.
