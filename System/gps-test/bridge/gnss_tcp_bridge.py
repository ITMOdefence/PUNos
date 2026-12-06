#!/usr/bin/env python3
import argparse
import socket
import threading
import queue
import time
import serial

HEX = b'0123456789abcdefABCDEF'
MAX_LINE = 256


def log(msg):
    print(time.strftime('%H:%M:%S'), msg, flush=True)


def nmea_ok(line):
    if len(line) < 9 or line[:1] != b'$' or line[-3:-2] != b'*':
        return False
    if any(c not in HEX for c in line[-2:]):
        return False
    if any(not 32 <= c <= 126 for c in line):
        return False
    x = 0
    for c in line[1:-3]:
        x ^= c
    return x == int(line[-2:], 16)


class NmeaParser:
    def __init__(self):
        self.buf = bytearray()
        self.bad = 0

    def feed(self, data):
        for c in data:
            if c == 36:  # '$': start or resynchronize
                if self.buf:
                    self.bad += 1
                self.buf = bytearray(b'$')
            elif self.buf:
                if c == 10:  # LF
                    line = bytes(self.buf).rstrip(b'\r')
                    self.buf.clear()
                    if nmea_ok(line):
                        yield line
                    else:
                        self.bad += 1
                elif (c == 13 or 32 <= c <= 126) and len(self.buf) < MAX_LINE:
                    self.buf.append(c)
                else:
                    self.bad += 1
                    self.buf.clear()


def open_serial(port, baud):
    ser = serial.Serial(port=None, baudrate=baud, timeout=0.2)
    ser.port = port
    ser.dtr = False
    ser.rts = False
    try:
        ser.open()
        return ser
    except BaseException:
        ser.close()
        raise


def tcp_worker(port, pending, stop, stats):
    sock = None
    retry = 0.0
    try:
        while not stop.is_set():
            try:
                data = pending.get(timeout=0.2)
            except queue.Empty:
                continue
            try:
                if sock is None:
                    if time.monotonic() < retry:
                        stats['dropped'] += 1
                        continue
                    sock = socket.create_connection(('127.0.0.1', port), timeout=1)
                    sock.settimeout(1)
                    stats['connected'] = True
                    log(f'TCP connected: 127.0.0.1:{port}')
                sock.sendall(data)
                stats['sent'] += 1
            except OSError:
                stats['dropped'] += 1
                if sock is not None:
                    sock.close()
                    sock = None
                    log('TCP disconnected')
                stats['connected'] = False
                retry = time.monotonic() + 2
            finally:
                pending.task_done()
    finally:
        if sock is not None:
            sock.close()
        stats['connected'] = False


def main():
    ap = argparse.ArgumentParser(description='ESP32 COM -> local TCP NMEA bridge')
    ap.add_argument('--port', default='COM3')
    ap.add_argument('--baud', type=int, default=115200)
    ap.add_argument('--tcp-port', type=int, default=19000)
    ap.add_argument('--no-tcp', action='store_true')
    ap.add_argument('--show-nmea', action='store_true')
    args = ap.parse_args()
    if not 1 <= args.tcp_port <= 65535 or args.baud <= 0:
        ap.error('Invalid port or baud rate')
    stop = threading.Event()
    pending = queue.Queue(maxsize=64)
    stats = dict(sent=0, dropped=0, connected=False)
    worker = None
    if not args.no_tcp:
        worker = threading.Thread(target=tcp_worker, args=(args.tcp_port, pending, stop, stats), daemon=True)
        worker.start()
    parser = NmeaParser()
    ser = None
    good = overflow = 0
    last_rmc = None
    fix = False
    report = time.monotonic()
    try:
        while True:
            if ser is None:
                try:
                    ser = open_serial(args.port, args.baud)
                    log(f'{args.port} opened @ {args.baud}')
                except (serial.SerialException, OSError) as e:
                    log(f'COM unavailable: {e}; retry in 2 s')
                    time.sleep(2)
                    continue
            try:
                data = ser.read(min(4096, max(1, ser.in_waiting)))
            except (serial.SerialException, OSError) as e:
                log(f'COM disconnected: {e}')
                ser.close()
                ser = None
                parser.buf.clear()
                last_rmc = None
                fix = False
                time.sleep(1)
                continue
            for line in parser.feed(data):
                good += 1
                fields = line.split(b',')
                if fields[0][3:] == b'RMC' and len(fields) > 2:
                    fix = fields[2] == b'A'
                    last_rmc = time.monotonic()
                if args.show_nmea:
                    print(line.decode('ascii'), flush=True)
                if worker is not None:
                    try:
                        pending.put_nowait(line + b'\r\n')
                    except queue.Full:
                        overflow += 1
            now = time.monotonic()
            if now - report >= 5:
                status = 'STALE/UNKNOWN' if last_rmc is None or now-last_rmc > 3 else ('YES' if fix else 'NO')
                tcp = 'OFF' if args.no_tcp else ('CONNECTED' if stats['connected'] else 'WAITING')
                log(f'NMEA OK={good} BAD={parser.bad} FIX={status} TCP={tcp} SENT={stats["sent"]} DROPPED={stats["dropped"]+overflow}')
                report = now
    except KeyboardInterrupt:
        log('Stopped')
    finally:
        stop.set()
        if ser is not None:
            ser.close()
        if worker is not None:
            worker.join(timeout=3)


if __name__ == '__main__':
    main()
