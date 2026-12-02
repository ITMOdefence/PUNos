"""Pass NetBro traffic through, duplicating or dropping the named test marker events."""

import json
import socket
from socketserver import BaseRequestHandler, ThreadingTCPServer
from threading import Thread


class Handler(BaseRequestHandler):
    def relay_commands(self, upstream):
        try:
            while chunk := self.request.recv(8192):
                upstream.sendall(chunk)
            upstream.shutdown(socket.SHUT_WR)
        except OSError:
            pass  # The test also stops and restarts the server.

    def handle(self):
        try:
            with socket.create_connection(self.server.upstream) as upstream, upstream.makefile("rb") as stream:
                Thread(target=self.relay_commands, args=(upstream,), daemon=True).start()
                while line := stream.readline(4096):
                    self.request.sendall(line)
                    if line == b"\r\n":
                        break
                # The real server sends each update as one final, unmasked text frame.
                while header := stream.read(2):
                    if len(header) != 2:
                        return
                    length = header[1] & 127
                    if length >= 126:
                        extension = stream.read(2 if length == 126 else 8)
                        length = int.from_bytes(extension, "big")
                        header += extension
                    payload = stream.read(length)
                    if len(payload) != length:
                        return
                    copies = 1
                    if header[0] == 0x81:
                        event = json.loads(payload)
                        if event["type"] == "marker_upserted":
                            copies = {"drop-on-b": 0, "duplicate-on-b": 2}.get(event["marker"]["kind"], 1)
                    self.request.sendall((header + payload) * copies)
        except OSError:
            pass


def start_proxy(stack, server_port):
    proxy = ThreadingTCPServer(("127.0.0.1", 0), Handler)
    proxy.daemon_threads = True
    proxy.upstream = ("127.0.0.1", server_port)
    stack.callback(proxy.server_close)
    Thread(target=proxy.serve_forever, daemon=True).start()
    stack.callback(proxy.shutdown)
    return proxy.server_address[1]
