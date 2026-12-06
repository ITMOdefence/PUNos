#!/usr/bin/env python3

import argparse
import socket
import time
import math


def nmea(payload):
    checksum = 0
    for byte in payload.encode("ascii"):
        checksum ^= byte
    return f"${payload}*{checksum:02X}\r\n".encode("ascii")


def coordinate(value, latitude):
    degrees = int(abs(value))
    minutes = (abs(value) - degrees) * 60

    if latitude:
        return f"{degrees:02d}{minutes:09.6f}", (
            "N" if value >= 0 else "S"
        )

    return f"{degrees:03d}{minutes:09.6f}", (
        "E" if value >= 0 else "W"
    )


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=19000)
    parser.add_argument("--interval", type=float, default=1.0)
    args = parser.parse_args()

    if args.interval <= 0:
        parser.error("Interval must be positive")

    center_lat = 59.9386
    center_lon = 30.3141
    step = 0

    try:
        with socket.create_connection(
            (args.host, args.port)
        ) as sock:

            print("Connected to PUNos")

            while True:
                angle = math.radians(step % 360)

                lat = center_lat + 0.001 * math.cos(angle)
                lon = center_lon + 0.002 * math.sin(angle)
                heading = float((step + 90) % 360)

                lat_nmea, ns = coordinate(lat, True)
                lon_nmea, ew = coordinate(lon, False)

                utc = time.strftime("%H%M%S", time.gmtime())

                gps = nmea(
                    f"GPGGA,{utc},{lat_nmea},{ns},"
                    f"{lon_nmea},{ew},1,08,0.9,"
                    "25.0,M,0.0,M,,"
                )

                mag = nmea(
                    f"PMAG,100,200,1500,{heading:.2f}"
                )

                sock.sendall(gps + mag)

                print(
                    f"lat={lat:.7f} lon={lon:.7f} "
                    f"heading={heading:.2f}",
                    flush=True
                )

                step += 5
                time.sleep(args.interval)

    except KeyboardInterrupt:
        print("\nStopped")


if __name__ == "__main__":
    main()
