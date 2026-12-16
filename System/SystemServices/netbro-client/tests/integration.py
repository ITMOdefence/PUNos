#!/usr/bin/env python3
"""Run two native clients against the NetBro server and two real brouk processes on Linux x86-64."""

import argparse
from contextlib import ExitStack
import importlib.util
import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import time

from fault_proxy import start_proxy


COMMANDS = "netbro.commands"
UPDATES = "netbro.updates"
CLIENT_ID = "netbro-client"
GAME_ID = "game"
TIMEOUT = 15


def build_brouk(checkout, directory):
    """Use a relative Unix socket so each instance can run in its own directory."""
    permissions = {
        CLIENT_ID: {"publish_topics": [UPDATES], "subscribe_topics": [COMMANDS]},
        GAME_ID: {"publish_topics": [COMMANDS], "subscribe_topics": [UPDATES]},
    }
    config = directory / "messaging.json"
    metadata = directory / "apps.json"
    build = directory / "build"
    config.write_text(json.dumps({"applications": permissions}))
    metadata.write_text(json.dumps({"applications": [{"application_id": name} for name in permissions]}))
    flags = """-DMSG_ENDPOINT='"msgserv.sock"' -DMSG_LOG_ENDPOINT='"logserv.sock"'"""
    subprocess.run(
        ["make", "-C", checkout, f"CONFIG={config}", f"METADATA={metadata}",
         f"SALT={directory / 'salt'}", "all"],
        check=True, env={**os.environ, "CPPFLAGS": flags, "BUILD_DIR": str(build)},
    )
    env = json.loads((build / "generated/environment.json").read_text())
    secrets = {name: entry.split("=", 1)[1] for name, entry in env.items()}
    return build / "msgserv", secrets


def stop(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


def start(stack, arguments, **options):
    process = subprocess.Popen(arguments, **options)
    stack.callback(stop, process)
    return process


def start_netbro(stack, binary, port, store):
    environment = {**os.environ, "PUNOS_MSG_SECRET": "test-secret", "NETBRO_APP_ID": "netbro-test"}
    process = start(stack, [binary, "127.0.0.1", str(port), store.path, "storage-test"],
                    env=environment)
    deadline = time.monotonic() + TIMEOUT
    while time.monotonic() < deadline and process.poll() is None:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=1):
                return process
        except OSError:
            time.sleep(0.03)
    raise RuntimeError(f"NetBro did not open port {port}, exit code {process.poll()}")


def command(app, **payload):
    return app.publish(COMMANDS, json.dumps(payload, ensure_ascii=False).encode())


def update(app, wire):
    kind, payload = app.next_unsolicited(wire.EVENT)
    assert kind == wire.EVENT
    frame = wire.Reader(payload)
    frame.fixed("<Q")
    assert frame.text() == CLIENT_ID
    assert frame.text() == UPDATES
    frame.fixed("<Q")
    event = json.loads(frame.blob())
    assert frame.done()
    return event


def participant(stack, location, args, wire, msgserv, secrets, port, invite="first"):
    location.mkdir()
    start(stack, [msgserv], cwd=location)
    endpoint = location / "msgserv.sock"
    wire.wait_for_socket(endpoint)
    app = wire.Client(endpoint)
    stack.callback(app.close)
    app.bind(GAME_ID, secrets[GAME_ID])
    app.subscribe(UPDATES)
    bridge = start(stack, [args.client, "127.0.0.1", str(port), endpoint],
                   env={**os.environ, "PUNOS_MSG_SECRET": secrets[CLIENT_ID]})
    # A publish with zero recipients has not reached the bridge and can be retried.
    deadline = time.monotonic() + TIMEOUT
    while time.monotonic() < deadline and bridge.poll() is None:
        delivered, dropped = command(app, type="join", request_id=location.name, invite=invite)
        assert dropped == 0
        if delivered:
            assert delivered == 1
            return app
        time.sleep(0.05)
    raise RuntimeError(f"bridge did not subscribe to {COMMANDS}, exit code {bridge.poll()}")


def snapshot(event, request, revision, markers):
    assert event == {"type": "snapshot", "session_id": "game-1", "field": {"width": 20, "height": 20},
                     "revision": revision, "markers": markers, "request_id": request}, event


def stop_store(store):
    store.stop_requested.set()
    store.join(timeout=5)
    store.listener.close()
    assert not store.is_alive()
    if store.failure is not None:
        raise store.failure


def scenario(args, wire, backend, directory, stack):
    msgserv, secrets = build_brouk(args.brouk, directory)
    store_dir = directory / "server"
    store_dir.mkdir()
    store = backend.Store(store_dir)
    store.start()
    stack.callback(stop_store, store)
    subprocess.run(["make", "-C", args.netbro], check=True)
    binary = args.netbro / "build/netbro"
    with socket.socket() as available:
        available.bind(("127.0.0.1", 0))
        port = available.getsockname()[1]
    server = start_netbro(stack, binary, port, store)
    a = participant(stack, directory / "a", args, wire, msgserv, secrets, port)
    b = participant(stack, directory / "b", args, wire, msgserv, secrets, start_proxy(stack, port))
    snapshot(update(a, wire), "a", 0, [])
    snapshot(update(b, wire), "b", 0, [])
    c = participant(stack, directory / "c", args, wire, msgserv, secrets, port, invite="second")
    large = update(c, wire)
    assert large["type"] == "snapshot" and large["session_id"] == "game-2"
    assert large["revision"] == 128 and large["request_id"] == "c"
    assert len(large["markers"]) == 128
    assert large["markers"][0]["kind"] == "語" * 21

    # A refused join must preserve A's active session and the invite used for recovery.
    assert command(a, type="join", request_id="wrong", invite="missing") == (1, 0)
    assert update(a, wire) == {"type": "error", "request_id": "wrong", "code": "invalid_invite"}

    assert command(a, type="upsert_marker", request_id="offline",
                   marker={"marker_id": "unavailable", "kind": "note", "x": 0, "y": 0}) == (1, 0)
    assert update(a, wire) == {"type": "error", "request_id": "offline", "code": "backend_unavailable"}

    marker = {"marker_id": "M7", "kind": "заметка", "x": 4, "y": 9}
    assert command(a, type="upsert_marker", request_id="move", marker=marker) == (1, 0)
    event = {"type": "marker_upserted", "session_id": "game-1", "revision": 1, "marker": marker}
    assert update(a, wire) == {**event, "request_id": "move"}
    assert update(b, wire) == event

    assert command(b, type="delete_marker", request_id="missing", marker_id="unknown") == (1, 0)
    assert update(b, wire) == {"type": "error", "request_id": "missing", "code": "marker_not_found"}
    assert command(b, type="join", request_id="refresh", invite="first") == (1, 0)
    snapshot(update(b, wire), "refresh", 1, [marker])

    assert command(b, type="delete_marker", request_id="remove", marker_id="M7") == (1, 0)
    event = {"type": "marker_deleted", "session_id": "game-1", "revision": 2, "marker_id": "M7"}
    assert update(a, wire) == event
    assert update(b, wire) == {**event, "request_id": "remove"}

    # B must publish a duplicated event just once, then resync after a dropped event.
    markers = []
    for index in range(32):
        item = {"marker_id": f"M{index:02d}-" + "x" * 60, "kind": "k" * 64, "x": 1, "y": 2}
        if index == 0:
            item["kind"] = "duplicate-on-b"
        markers.append(item)
        assert command(a, type="upsert_marker", request_id=str(index), marker=item) == (1, 0)
        assert update(a, wire)["revision"] == index + 3
        assert update(b, wire)["marker"] == item
    for index, kind in enumerate(("drop-on-b", "after-gap")):
        markers[index] = {**markers[index], "kind": kind}
        assert command(a, type="upsert_marker", request_id=kind, marker=markers[index]) == (1, 0)
        assert update(a, wire)["request_id"] == kind
    recovered = update(b, wire)
    snapshot(recovered, recovered["request_id"], 4 + len(markers), markers)

    # A committed write with a lost reply yields an uncertain result and closes
    # both session sockets. Rejoining reveals the write in the persisted snapshot.
    lost = {"marker_id": "lost", "kind": "note", "x": 1, "y": 2}
    assert command(a, type="upsert_marker", request_id="lost-write", marker=lost) == (1, 0)
    assert update(a, wire) == {"type": "error", "request_id": "lost-write", "code": "delivery_unknown"}
    persisted = markers + [lost]
    for app in (a, b):
        event = update(app, wire)
        snapshot(event, event["request_id"], 5 + len(markers), persisted)

    # The backend keeps the session and revision across a NetBro process restart.
    stop(server)
    start_netbro(stack, binary, port, store)
    for app in (a, b):
        event = update(app, wire)
        snapshot(event, event["request_id"], 5 + len(markers), persisted)
    large = update(c, wire)
    assert large["type"] == "snapshot" and large["revision"] == 128
    assert large["session_id"] == "game-2" and len(large["markers"]) == 128
    print("Join, broadcast, errors, duplicate suppression, gap recovery, uncertain write and persistent restart passed.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--client", type=Path, required=True, help="Built PUNos netbro-client binary")
    parser.add_argument("--netbro", type=Path, required=True, help="NetBro main checkout with the server backend test")
    parser.add_argument("--brouk", type=Path, required=True, help="brouk checkout with make vendor completed")
    args = parser.parse_args()
    args.client, args.netbro, args.brouk = args.client.resolve(), args.netbro.resolve(), args.brouk.resolve()
    # The upstream integration client implements brouk's actual app-side IPC protocol.
    spec = importlib.util.spec_from_file_location("brouk_integration", args.brouk / "tests/integration.py")
    wire = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(wire)
    backend_spec = importlib.util.spec_from_file_location("netbro_integration", args.netbro / "tests/integration.py")
    backend = importlib.util.module_from_spec(backend_spec)
    backend_spec.loader.exec_module(backend)
    with tempfile.TemporaryDirectory(prefix="netbro-") as directory, ExitStack() as stack:
        scenario(args, wire, backend, Path(directory), stack)


if __name__ == "__main__":
    main()
