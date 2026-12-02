#!/usr/bin/env python3
"""Exercise the shipped NetBro permissions profile through real native peers.

Changing either role's publish/subscribe rights must break this test. Messages
are opaque transport fixtures; no test peer implements or confirms server state.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
APP = "netbro-app"
CLIENT = "netbro-client"


class Peer:
    def __init__(self, binary, directory, endpoint, app_id, secret):
        self.control = directory / "input"
        self.log = directory / "output"
        directory.mkdir()
        self.output = self.log.open("w")
        env = dict(os.environ)
        env.pop("PUNOS_MSG_SECRET", None)
        if secret is not None:
            env["PUNOS_MSG_SECRET"] = secret
        topic = "netbro.updates" if app_id == APP else "netbro.commands"
        try:
            self.process = subprocess.Popen(
                [str(binary), app_id, str(endpoint), str(self.control), topic],
                env=env, stdout=self.output, stderr=subprocess.STDOUT)
        except BaseException:
            self.output.close()
            raise

    def lines(self):
        return [line[:-1] for line in self.log.read_text().splitlines(keepends=True)
                if line.endswith("\n")]

    def count(self, prefix):
        return sum(line.startswith(prefix) for line in self.lines())

    def wait(self, prefix, count=1):
        def observed():
            assert self.process.poll() is None, (self.process.returncode, self.lines())
            return self.count(prefix) >= count
        try:
            wait_for(observed, f"{prefix} x{count}: {self.log}")
        except AssertionError as error:
            raise AssertionError(f"{error}; recent output: " +
                                 repr([line[:200] for line in self.lines()[-8:]])) from error

    def command(self, operation, topic, payload=b""):
        assert not self.control.exists(), "previous action has not been consumed"
        temporary = self.control.with_suffix(".tmp")
        data = operation.encode() + b"\t" + topic.encode()
        if operation == "P":
            data += b"\t" + payload
        temporary.write_bytes(data)
        temporary.replace(self.control)

    def stop(self):
        try:
            assert finish(self.process) == 0, self.lines()
        finally:
            self.output.close()


def build(tree, directory, profile):
    config = json.loads(profile.read_text())
    # Register actual test ELF programs for the two profile identities. A profile
    # alone must never insert nonexistent executables into the production image.
    metadata = {"applications": [{"application_id": name} for name in (APP, CLIENT)]}
    registry = {"services": [{"service_id": "msgserv", "enabled": True, "critical": False}]}
    for name, value in (("rights", config), ("apps", metadata), ("registry", registry)):
        (directory / (name + ".json")).write_text(json.dumps(value))
    (directory / "salt").write_bytes(b"local-netbro-test-only-salt-000001")
    generated = directory / "generated"
    subprocess.run([sys.executable, str(ROOT / "tools/generate_messaging.py"),
                    "--config", str(directory / "rights.json"),
                    "--metadata", str(directory / "apps.json"),
                    "--registry", str(directory / "registry.json"),
                    "--salt-file", str(directory / "salt"), "--output", str(generated),
                    "--require-service", "msgserv"], check=True)
    endpoint = directory / "broker.sock"
    broker = directory / "msgserv"
    compile_and_link(tree, sorted((ROOT / "src").glob("*.c")) +
                     [generated / "messaging_catalog.c"], broker,
                     [ROOT / "include", ROOT / "src", generated],
                     [f'MSG_ENDPOINT="{endpoint}"',
                      'MSG_LOG_ENDPOINT="/nonexistent/netbro-test-logserv.sock"'])
    peer = directory / "netbro-peer"
    compile_and_link(tree, [ROOT / "tests/netbro_peer.c"], peer,
                     [tree.appframework / "include", tree.appframework / "src"],
                     with_library=True)
    secrets = json.loads((generated / "environment.json").read_text())
    return broker, peer, endpoint, {key: value.split("=", 1)[1] for key, value in secrets.items()}


def scenario(broker_binary, peer_binary, endpoint, secrets, directory):
    broker = None
    peers = []
    broker_output = (directory / "broker.log").open("w")

    def start_broker():
        process = subprocess.Popen([str(broker_binary)], stdout=broker_output,
                                   stderr=subprocess.STDOUT)
        def ready():
            assert process.poll() is None, "broker exited before opening its socket"
            return endpoint.exists()
        try:
            wait_for(ready, "broker socket")
        except BaseException:
            finish(process)
            raise
        return process

    def start(name, identity, secret):
        peer = Peer(peer_binary, directory / name, endpoint, identity, secret)
        peers.append(peer)
        return peer

    def exchange(sender, receiver, topic, sender_id, payload):
        events = receiver.count("EVENT ")
        own_events = sender.count("EVENT ")
        replies = sender.count("PUB 0 1 0")
        sender.command("P", topic, payload)
        sender.wait("PUB 0 1 0", replies + 1)
        receiver.wait("EVENT ", events + 1)
        got = receiver.lines()[-1].split(" ", 4)
        assert got[0:3] == ["EVENT", sender_id, topic], got
        assert int(got[3]) >= 1, got
        assert bytes.fromhex(got[4]) == payload, "payload was changed or truncated"
        assert receiver.count("EVENT ") == events + 1, "duplicate delivery"
        assert sender.count("EVENT ") == own_events, "sender received its own publication"

    try:
        broker = start_broker()
        app = start("app", APP, secrets[APP])
        client = start("client", CLIENT, secrets[CLIENT])
        for peer in (app, client):
            peer.wait("LINK 0")
            peer.wait("SUB 0")

        command = b'{"type":"upsert_marker","request_id":"r2","marker":{"marker_id":"M7","kind":"note","x":4,"y":9}}'
        update = '{"type":"marker_upserted","session_id":"game-1","revision":1,"marker":{"marker_id":"M7","kind":"заметка","x":4,"y":9}}'.encode()
        exchange(app, client, "netbro.commands", APP, command)
        exchange(client, app, "netbro.updates", CLIENT, update)
        # A local snapshot can be much larger than an individual command.
        exchange(client, app, "netbro.updates", CLIENT,
                 b'{"type":"snapshot","data":"' + b"x" * 40000 + b'"}')
        print("NetBro: commands, updates, UTF-8, sender and 40 KiB payload passed")

        for peer, forbidden_publish, forbidden_subscribe in (
                (app, "netbro.updates", "netbro.commands"),
                (client, "netbro.commands", "netbro.updates")):
            for operation, forbidden, result in (("P", forbidden_publish, "PUB 7"),
                                                  ("S", forbidden_subscribe, "SUB 7")):
                previous = peer.count(result)
                peer.command(operation, forbidden, b"forbidden")
                peer.wait(result, previous + 1)
        # A later valid event is a barrier: no denied publication reached either
        # participant, and failed subscription did not remove the allowed one.
        exchange(app, client, "netbro.commands", APP, b"after-denial")
        exchange(client, app, "netbro.updates", CLIENT, b"after-denial")
        assert app.count("EVENT ") == 3 and client.count("EVENT ") == 2
        print("NetBro: reverse publishing/subscribing denied; allowed exchange preserved")

        wrong = start("wrong", APP, "incorrect-secret")
        wrong.wait("LINK 7")
        wrong.stop()
        peers.remove(wrong)
        missing = start("missing", APP, None)
        assert missing.process.wait(timeout=10) == 0
        assert missing.lines() == ["START 12"], missing.lines()
        missing.stop()
        peers.remove(missing)
        print("NetBro: missing and incorrect secrets rejected")

        assert finish(broker) == 0
        broker = None
        for peer in (app, client):
            peer.wait("LINK ", 2)
        endpoint.unlink(missing_ok=True)
        broker = start_broker()
        for peer in (app, client):
            peer.wait("LINK 0", 2)
        # The first successfully delivered publication proves the receiver's
        # remembered subscription was restored. Do not retry commands on the
        # caller's behalf: wait for each resubscription using an ordered probe.
        # Existing link callback precedes acknowledgement of auto-resubscribe.
        # Send an explicit subscribe and await its reply as an ordering barrier.
        for peer, topic in ((app, "netbro.updates"), (client, "netbro.commands")):
            peer.command("S", topic)
            peer.wait("SUB 6")
        exchange(app, client, "netbro.commands", APP, b"after-restart")
        exchange(client, app, "netbro.updates", CLIENT, b"after-restart")
        print("NetBro: broker restart, reconnect and subscriptions restored")
    finally:
        # Attempt every cleanup even if a participant failed.
        failures = []
        for peer in peers:
            try:
                peer.stop()
            except Exception as error:
                failures.append(str(error))
        if broker is not None:
            try:
                assert finish(broker) == 0
            except Exception as error:
                failures.append(str(error))
        broker_output.close()
        if failures:
            raise AssertionError("cleanup: " + "; ".join(failures))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--punos", required=True, type=Path)
    args = parser.parse_args()
    args.punos = args.punos.resolve()
    profile = ROOT / "config/netbro.json"
    assert profile.is_file(), f"Missing NetBro permissions profile: {profile}"
    # Reuse the repository's existing native compiler/linker and bounded process
    # utilities; no libc ABI or fake IPC implementation is substituted.
    sys.path.insert(0, str(args.punos / "System/ApplicationLayer/appframework/tests/system"))
    global Tree, compile_and_link, finish, wait_for
    from host_integration import Tree, compile_and_link, finish, wait_for
    subprocess.run(["make", "-C", str(args.punos / "System/ApplicationLayer/appframework"),
                    "dependencies", "all"], check=True)
    for library in ("libfile", "libprocess", "libthread", "libsync"):
        subprocess.run(["make", "-C", str(args.punos / "System/SystemLibs" / library), "all"], check=True)
    subprocess.run(["make", "-C", str(args.punos / "System/SpecialLibs/loglib"), "all"], check=True)
    tree = Tree(args.punos, args.punos / "System/ApplicationLayer/appframework/build/libappframework.a")
    with tempfile.TemporaryDirectory(prefix="netbro-", dir="/tmp") as temporary:
        directory = Path(temporary)
        scenario(*build(tree, directory, profile), directory)
    return 0


if __name__ == "__main__":
    sys.exit(main())
