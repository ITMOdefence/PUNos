#!/usr/bin/env python3
"""Host-side viewer for the PUNos live QEMU session.

Two display modes are available:

- Panel mode (``--panel-image`` or ``--panel-ppm``): repeatedly extracts
  ``/punos.ppm`` from the raw ext4 data image (or reads a PPM file) and renders
  it in a Tk window. PUNos renders its GUI through the software display backend
  and captures every presented frame there; QEMU's VNC framebuffer only shows
  the boot screen. The VNC connection to QEMU is still used as the input
  channel, so keyboard keys 1..4 switch the panel pages (2 = Camera).
- Generic RFB mode (no panel option): connects to QEMU's built-in VNC server,
  renders its framebuffer and forwards keyboard and pointer input.

This is a host development helper, not part of the PUNos guest. It needs
Python 3 with tkinter, Pillow and numpy; panel-image mode also needs e2fsck
and debugfs. The raw ext4 image is copied before repair/extraction and is never
modified by this tool.
"""

import argparse
import io
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

try:
    import numpy as np
    from PIL import Image, ImageTk
    import tkinter as tk
except ImportError as error:  # pragma: no cover - host tool error path
    print("vnc-viewer.py needs Python 3 with tkinter, Pillow and numpy: %s"
          % error, file=sys.stderr)
    sys.exit(1)


KEY_SYMBOLS = {
    "Return": 0xFF0D,
    "Escape": 0xFF1B,
    "BackSpace": 0xFF08,
    "Tab": 0xFF09,
    "space": 0x20,
    "Delete": 0xFFFF,
    "Home": 0xFF50,
    "End": 0xFF57,
    "Prior": 0xFF55,
    "Next": 0xFF56,
    "Left": 0xFF51,
    "Up": 0xFF52,
    "Right": 0xFF53,
    "Down": 0xFF54,
}


def recv_exact(sock, size):
    chunks = []
    remaining = size
    while remaining:
        chunk = sock.recv(remaining)
        if not chunk:
            raise ConnectionError("VNC connection closed")
        chunks.append(chunk)
        remaining -= len(chunk)
    return b"".join(chunks)


class VncClient:
    """Minimal RFB 3.8 client using only Raw encoding."""

    def __init__(self, host, port):
        self.host = host
        self.port = port
        self.sock = None
        self.send_lock = threading.Lock()
        self.frame_lock = threading.Lock()
        self.width = 0
        self.height = 0
        self.frame = None
        self.version = 0
        self.connected = False
        self.error = ""
        self.closed = False
        self.thread = threading.Thread(target=self._run, daemon=True)

    def start(self):
        self.thread.start()

    def close(self):
        self.closed = True
        sock = self.sock
        if sock is not None:
            try:
                sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                sock.close()
            except OSError:
                pass
        self.sock = None

    def _send(self, data):
        with self.send_lock:
            if self.sock is None:
                raise ConnectionError("VNC connection closed")
            self.sock.sendall(data)

    def _connect(self):
        deadline = time.time() + 45.0
        while not self.closed:
            try:
                sock = socket.create_connection((self.host, self.port), 1.0)
                break
            except OSError:
                if time.time() >= deadline:
                    raise ConnectionError(
                        "could not connect to VNC %s:%d" % (self.host, self.port))
                time.sleep(0.15)
        else:
            raise ConnectionError("viewer closed")
        sock.settimeout(5.0)
        self.sock = sock

        banner = recv_exact(sock, 12)
        if not banner.startswith(b"RFB "):
            raise ConnectionError("invalid VNC banner")
        sock.sendall(b"RFB 003.008\n")

        count = recv_exact(sock, 1)[0]
        if count == 0:
            length = struct.unpack(">I", recv_exact(sock, 4))[0]
            reason = recv_exact(sock, length).decode("utf-8", "replace")
            raise ConnectionError("VNC refused connection: %s" % reason)
        security = recv_exact(sock, count)
        if 1 not in security:
            raise ConnectionError(
                "VNC server requires authentication (types %s)" % list(security))
        sock.sendall(b"\x01")
        result = struct.unpack(">I", recv_exact(sock, 4))[0]
        if result != 0:
            raise ConnectionError("VNC security handshake failed")

        sock.sendall(b"\x01")  # Shared session.
        width, height = struct.unpack(">HH", recv_exact(sock, 4))
        if width == 0 or height == 0:
            raise ConnectionError("VNC server reported an empty framebuffer")
        recv_exact(sock, 16)  # Server pixel format; we request our own below.
        name_length = struct.unpack(">I", recv_exact(sock, 4))[0]
        if name_length:
            recv_exact(sock, name_length)

        # Request a fixed 32-bit little-endian BGRX layout (red shift 16).
        pixel_format = struct.pack(">BBBBHHHBBBxxx", 32, 24, 0, 1,
                                   255, 255, 255, 16, 8, 0)
        sock.sendall(struct.pack(">Bxxx", 0) + pixel_format)
        sock.sendall(struct.pack(">BxHi", 2, 1, 0))  # Raw encoding only.
        with self.frame_lock:
            self.width = width
            self.height = height
            self.frame = np.zeros((height, width, 3), dtype=np.uint8)
            self.version += 1
        self.connected = True
        self.error = ""
        self._request_update(width, height, full=True)

    def _request_update(self, width, height, full):
        self._send(struct.pack(">BBHHHH", 3, 0 if full else 1,
                               0, 0, width, height))

    def _handle_update(self):
        recv_exact(self.sock, 1)  # Padding.
        (rect_count,) = struct.unpack(">H", recv_exact(self.sock, 2))
        for _ in range(rect_count):
            x, y, width, height, encoding = struct.unpack(
                ">HHHHi", recv_exact(self.sock, 12))
            if encoding == 0:
                raw = recv_exact(self.sock, width * height * 4)
                pixels = np.frombuffer(raw, dtype=np.uint8).reshape(
                    height, width, 4)
                with self.frame_lock:
                    if self.frame is None:
                        continue
                    max_h = min(height, self.frame.shape[0] - y)
                    max_w = min(width, self.frame.shape[1] - x)
                    if max_h > 0 and max_w > 0:
                        self.frame[y:y + max_h, x:x + max_w, 0] = \
                            pixels[:max_h, :max_w, 2]
                        self.frame[y:y + max_h, x:x + max_w, 1] = \
                            pixels[:max_h, :max_w, 1]
                        self.frame[y:y + max_h, x:x + max_w, 2] = \
                            pixels[:max_h, :max_w, 0]
            elif encoding == -223:  # DesktopSize pseudo-encoding.
                self.width = width
                self.height = height
                with self.frame_lock:
                    self.frame = np.zeros((height, width, 3), dtype=np.uint8)
            else:
                raise ConnectionError("unsupported VNC encoding %d" % encoding)
        with self.frame_lock:
            self.version += 1
        self._request_update(self.width, self.height, full=False)

    def _run(self):
        while not self.closed:
            try:
                self._connect()
                while not self.closed:
                    message_type = recv_exact(self.sock, 1)[0]
                    if message_type == 0:
                        self._handle_update()
                    elif message_type == 1:
                        header = recv_exact(self.sock, 5)
                        count = struct.unpack(">H", header[3:5])[0]
                        recv_exact(self.sock, count * 6)
                    elif message_type == 2:
                        pass  # Bell.
                    elif message_type == 3:
                        recv_exact(self.sock, 3)
                        length = struct.unpack(">I", recv_exact(self.sock, 4))[0]
                        recv_exact(self.sock, length)
                    else:
                        raise ConnectionError(
                            "unexpected VNC message %d" % message_type)
            except (OSError, ConnectionError) as error:
                if not self.closed:
                    self.error = str(error)
                    self.connected = False
                try:
                    if self.sock is not None:
                        self.sock.close()
                except OSError:
                    pass
                self.sock = None
                if not self.closed:
                    time.sleep(0.3)
            except Exception as error:  # Keep the GUI alive on bad frames.
                self.error = str(error)
                self.connected = False
                try:
                    if self.sock is not None:
                        self.sock.close()
                except OSError:
                    pass
                self.sock = None
                if not self.closed:
                    time.sleep(0.3)

    def snapshot(self):
        with self.frame_lock:
            if self.frame is None:
                return None, 0
            return self.frame.copy(), self.version

    def key(self, keysym, down):
        if not self.connected or self.sock is None or keysym is None:
            return
        try:
            self._send(struct.pack(">BBxxI", 4, 1 if down else 0, keysym))
        except OSError:
            pass

    def pointer(self, mask, x, y):
        if not self.connected or self.sock is None:
            return
        x = max(0, min(self.width - 1, int(x)))
        y = max(0, min(self.height - 1, int(y)))
        try:
            self._send(struct.pack(">BBHH", 5, mask, x, y))
        except OSError:
            pass


class PanelPpmClient:
    """Reads the panel capture written by the guest into the raw data image.

    The guest keeps recent ext4 metadata in the journal while it runs, so the
    image is copied to a temporary file, repaired with e2fsck and read with
    debugfs. The source image is never modified.
    """

    def __init__(self, image=None, ppm=None, guest_file="/punos.ppm",
                 interval=0.5):
        self.image = image
        self.ppm = ppm
        self.guest_file = guest_file
        self.interval = max(0.1, interval)
        self.frame_lock = threading.Lock()
        self.frame = None
        self.version = 0
        self.error = ""
        self.closed = False
        self.temp_path = None
        if image is not None:
            fd, self.temp_path = tempfile.mkstemp(prefix="punos-panel-",
                                                   suffix=".img")
            os.close(fd)
        self.thread = threading.Thread(target=self._run, daemon=True)

    def start(self):
        if self.image is not None:
            for tool in ("e2fsck", "debugfs"):
                if shutil.which(tool) is None:
                    raise RuntimeError("required host tool is missing: %s"
                                       % tool)
        self.thread.start()

    def close(self):
        self.closed = True
        if self.temp_path is not None:
            try:
                os.unlink(self.temp_path)
            except OSError:
                pass
            self.temp_path = None

    def _read_raw(self):
        if self.ppm is not None:
            with open(self.ppm, "rb") as stream:
                return stream.read()
        shutil.copyfile(self.image, self.temp_path)
        subprocess.run(["e2fsck", "-fy", self.temp_path],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                       check=False)
        result = subprocess.run(
            ["debugfs", "-R", "cat %s" % self.guest_file, self.temp_path],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, check=False)
        if result.returncode != 0:
            raise RuntimeError("debugfs could not read %s" % self.guest_file)
        return result.stdout

    def _run(self):
        while not self.closed:
            try:
                raw = self._read_raw()
                if not raw.startswith(b"P6\n"):
                    raise RuntimeError("waiting for %s in the guest"
                                       % self.guest_file)
                image = Image.open(io.BytesIO(raw))
                image.load()
                frame = np.asarray(image.convert("RGB"), dtype=np.uint8)
                with self.frame_lock:
                    if self.frame is None or self.frame.shape != frame.shape \
                            or not np.array_equal(self.frame, frame):
                        self.frame = frame
                        self.version += 1
                    self.error = ""
            except Exception as error:  # Keep polling while QEMU boots.
                if not self.closed:
                    with self.frame_lock:
                        self.error = str(error)
            deadline = time.time() + self.interval
            while not self.closed and time.time() < deadline:
                time.sleep(0.05)

    def snapshot(self):
        with self.frame_lock:
            if self.frame is None:
                return None, 0
            return self.frame, self.version


def keysym_for(event):
    if event.char and len(event.char) == 1 and 32 <= ord(event.char) <= 126:
        return ord(event.char)
    return KEY_SYMBOLS.get(event.keysym)


class ViewerWindow:
    def __init__(self, host, port, panel_client=None):
        self.client = VncClient(host, port)
        self.panel_client = panel_client
        self.source = panel_client if panel_client is not None else self.client
        self.root = tk.Tk()
        if panel_client is not None:
            self.root.title("PUNos System Panel")
        else:
            self.root.title("PUNos GUI - VNC %s:%d" % (host, port))
        self.root.configure(bg="black")
        self.root.protocol("WM_DELETE_WINDOW", self.close)

        self.status = tk.StringVar(value="Connecting to PUNos display...")
        self.status_label = tk.Label(self.root, textvariable=self.status,
                                     fg="#d0d8e8", bg="#0e121c",
                                     font=("monospace", 10), anchor="w")
        self.status_label.pack(side="bottom", fill="x")
        self.canvas = tk.Canvas(self.root, bg="black",
                                highlightthickness=0, width=432, height=768)
        self.canvas.pack(side="top", fill="both", expand=True)

        self.photo = None
        self.last_version = -1
        self.display_width = 1
        self.display_height = 1
        self.pointer_mask = 0
        self.drag_mask = 0

        self.root.bind_all("<KeyPress>", self.on_key_press)
        self.root.bind_all("<KeyRelease>", self.on_key_release)
        self.root.bind("<Button-1>", self.on_focus_click, add="+")
        if panel_client is None:
            self.canvas.bind("<ButtonPress-1>", self.on_button_press)
            self.canvas.bind("<ButtonRelease-1>", self.on_button_release)
            self.canvas.bind("<B1-Motion>", self.on_motion)
            self.canvas.bind("<ButtonPress-3>", self.on_button_press)
            self.canvas.bind("<ButtonRelease-3>", self.on_button_release)
            self.canvas.bind("<B3-Motion>", self.on_motion)

        if panel_client is not None:
            panel_client.start()
        self.client.start()
        self.root.after(40, self.poll)
        self.root.after(100, self.grab_focus)

    def grab_focus(self):
        try:
            self.root.lift()
            self.root.focus_force()
            self.canvas.focus_set()
        except tk.TclError:
            pass

    def on_focus_click(self, _event):
        self.canvas.focus_set()

    def close(self):
        self.client.close()
        if self.panel_client is not None:
            self.panel_client.close()
        try:
            self.root.destroy()
        except tk.TclError:
            pass

    def fit_scale(self, width, height):
        screen_w = max(self.root.winfo_screenwidth(), 320)
        screen_h = max(self.root.winfo_screenheight(), 320)
        max_w = screen_w * 0.9
        max_h = screen_h * 0.9
        return min(1.0, max_w / width, max_h / height)

    def poll(self):
        if not self.root.winfo_exists():
            return
        frame, version = self.source.snapshot()
        if frame is not None and version != self.last_version:
            self.last_version = version
            height, width = frame.shape[0], frame.shape[1]
            image = Image.fromarray(frame)
            scale = self.fit_scale(width, height)
            if scale < 1.0:
                image = image.resize(
                    (max(1, int(width * scale)), max(1, int(height * scale))),
                    Image.Resampling.BILINEAR)
            self.photo = ImageTk.PhotoImage(image)
            self.display_width = image.width
            self.display_height = image.height
            self.canvas.delete("all")
            self.canvas.create_image(0, 0, anchor="nw", image=self.photo)
            self.canvas.config(width=self.display_width,
                               height=self.display_height)
            self.root.update_idletasks()
        if self.panel_client is not None:
            if frame is None:
                detail = self.panel_client.error or "waiting for guest frame..."
                self.status.set("PUNos panel: %s" % detail)
            elif not self.client.connected:
                self.status.set(
                    "PUNos panel (input channel: %s)"
                    % (self.client.error or "connecting..."))
            else:
                self.status.set(
                    "PUNos panel - keys 1..4 switch pages (2=Camera)")
        elif self.client.error:
            self.status.set("VNC: %s - retrying..." % self.client.error)
        elif self.client.connected:
            self.status.set(
                "PUNos live - keys 1..4 switch pages (2=Camera), click to touch")
        self.root.after(40, self.poll)

    def map_pointer(self, event):
        x = max(0, min(self.display_width - 1, event.x))
        y = max(0, min(self.display_height - 1, event.y))
        fb_x = x * self.client.width / max(1, self.display_width)
        fb_y = y * self.client.height / max(1, self.display_height)
        return fb_x, fb_y

    def on_key_press(self, event):
        self.client.key(keysym_for(event), True)

    def on_key_release(self, event):
        self.client.key(keysym_for(event), False)

    def on_button_press(self, event):
        mask = 1 if event.num == 1 else 4
        self.drag_mask = mask
        self.pointer_mask = mask
        self.client.pointer(self.pointer_mask, *self.map_pointer(event))

    def on_button_release(self, event):
        self.drag_mask = 0
        self.pointer_mask = 0
        self.client.pointer(0, *self.map_pointer(event))

    def on_motion(self, event):
        self.client.pointer(self.drag_mask, *self.map_pointer(event))

    def run(self):
        self.root.mainloop()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, required=True,
                        help="QEMU VNC port (display or input channel)")
    panel = parser.add_mutually_exclusive_group()
    panel.add_argument("--panel-image",
                       help="raw ext4 image containing the guest PPM capture")
    panel.add_argument("--panel-ppm",
                       help="host PPM file to display instead of the VNC screen")
    parser.add_argument("--panel-file", default="/punos.ppm",
                        help="guest capture path inside --panel-image")
    parser.add_argument("--panel-interval", type=float, default=0.5,
                        help="seconds between panel capture reads")
    args = parser.parse_args()
    panel_client = None
    if args.panel_image or args.panel_ppm:
        panel_client = PanelPpmClient(image=args.panel_image, ppm=args.panel_ppm,
                                      guest_file=args.panel_file,
                                      interval=args.panel_interval)
    ViewerWindow(args.host, args.port, panel_client).run()


if __name__ == "__main__":
    main()
