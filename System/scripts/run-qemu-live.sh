#!/usr/bin/env bash

# Interactive PUNos session: boots the GUI-profile initramfs with a persistent
# ext4 data image, attaches QEMU's serial console to the terminal and opens a
# host-side panel viewer. The viewer renders the frame captured by displayserv
# at /data/punos.ppm (extracted read-only from a copy of the live image) and
# uses QEMU's built-in VNC server as the keyboard input channel: keys 1..4
# switch pages (2 = Camera).
#
# initserv starts the native shell service, which prints "PUNos shell: ready"
# and the "punos>" prompt. Type "gui" there to launch system-panel through
# appserv. The panel captures its frame to /punos.ppm on the /data volume.
#
# Environment:
#   PUNOS_LIVE_DATA_IMAGE   raw ext4 data image (default: System/images/punos-live-data.img)
#   PUNOS_KERNEL_IMAGE      kernel bzImage
#   PUNOS_INITRAMFS_IMAGE   initramfs built with PUNOS_GUI_PROFILE=1
#   PUNOS_DOCKER_IMAGE      container image used when native QEMU is unavailable
#   PUNOS_LIVE_VNC_DISPLAY  VNC display number (default: first free 5907..5999)
#   PUNOS_LIVE_VIEWER       set to 0 to disable the host GUI viewer window
#
# Quit QEMU with Ctrl+A, then X.

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
SYSTEM_DIR="$(cd -- "${SCRIPT_DIR}/.." && pwd)"
KERNEL_IMAGE="${PUNOS_KERNEL_IMAGE:-${SYSTEM_DIR}/linux-build/arch/x86/boot/bzImage}"
INITRAMFS_IMAGE="${PUNOS_INITRAMFS_IMAGE:-${SYSTEM_DIR}/images/punos-initramfs.cpio.gz}"
DOCKER_IMAGE="${PUNOS_DOCKER_IMAGE:-punos-qemu}"
DATA_IMAGE="${PUNOS_LIVE_DATA_IMAGE:-${SYSTEM_DIR}/images/punos-live-data.img}"

for command_name in mkfs.ext4 truncate e2fsck; do
    if ! command -v "${command_name}" >/dev/null 2>&1; then
        echo "Required command is not installed: ${command_name}" >&2
        exit 1
    fi
done
if [[ ! -f "${KERNEL_IMAGE}" || ! -f "${INITRAMFS_IMAGE}" ]]; then
    echo "Build the kernel and the GUI initramfs first:" >&2
    echo "  LC_ALL=C PUNOS_IMAGE_MODE=production PUNOS_GUI_PROFILE=1 ./System/scripts/build-initramfs.sh" >&2
    exit 1
fi

pick_vnc_display() {
    python3 - <<'PY'
import socket

for display in range(7, 100):
    port = 5900 + display
    sock = socket.socket()
    try:
        sock.bind(("127.0.0.1", port))
    except OSError:
        continue
    finally:
        sock.close()
    print(display)
    break
PY
}

if [[ -z "${PUNOS_LIVE_VNC_DISPLAY:-}" ]]; then
    if command -v python3 >/dev/null 2>&1; then
        VNC_DISPLAY="$(pick_vnc_display)"
        if [[ -z "${VNC_DISPLAY}" ]]; then
            echo "No free VNC display number in 5907..5999; set PUNOS_LIVE_VNC_DISPLAY." >&2
            exit 1
        fi
    else
        VNC_DISPLAY=7
    fi
else
    VNC_DISPLAY="${PUNOS_LIVE_VNC_DISPLAY}"
fi
if [[ ! "${VNC_DISPLAY}" =~ ^[0-9]+$ ]]; then
    echo "PUNOS_LIVE_VNC_DISPLAY must be a non-negative display number." >&2
    exit 1
fi
VNC_PORT="$((5900 + VNC_DISPLAY))"

mkdir -p "$(dirname -- "${DATA_IMAGE}")"
DATA_DIR="$(cd -- "$(dirname -- "${DATA_IMAGE}")" && pwd)"
DATA_IMAGE="${DATA_DIR}/$(basename -- "${DATA_IMAGE}")"
DATA_NAME="$(basename -- "${DATA_IMAGE}")"
if [[ ! -f "${DATA_IMAGE}" ]]; then
    truncate -s 64M "${DATA_IMAGE}"
    mkfs.ext4 -F -q "${DATA_IMAGE}"
else
    # Recover a data image left by an interrupted previous session.
    e2fsck -fy "${DATA_IMAGE}" >/dev/null 2>&1 || true
fi

VIEWER_PID=""
cleanup() {
    if [[ -n "${VIEWER_PID}" ]]; then
        kill "${VIEWER_PID}" 2>/dev/null || true
        wait "${VIEWER_PID}" 2>/dev/null || true
    fi
}
trap cleanup EXIT

if [[ "${PUNOS_LIVE_VIEWER:-1}" != 0 ]]; then
    if [[ -n "${DISPLAY:-}" ]] && command -v python3 >/dev/null 2>&1 &&
       python3 -c 'import tkinter, numpy, PIL' >/dev/null 2>&1; then
        python3 "${SCRIPT_DIR}/vnc-viewer.py" --host 127.0.0.1 \
            --port "${VNC_PORT}" --panel-image "${DATA_IMAGE}" \
            --panel-file /punos.ppm &
        VIEWER_PID=$!
        echo "PUNos panel viewer: VNC input 127.0.0.1:${VNC_PORT}, capture ${DATA_IMAGE}:/punos.ppm"
    elif [[ -n "${DISPLAY:-}" ]]; then
        echo "VNC viewer unavailable (needs python3 with tkinter, Pillow, numpy); serial console only." >&2
    else
        echo "No X11 DISPLAY for the viewer; serial console only." >&2
    fi
fi

KERNEL_COMMAND_LINE='console=ttyS0,115200 earlyprintk=serial,ttyS0,115200 rdinit=/init panic=-1 loglevel=6 punos.data=/dev/vda'
echo "PUNos live data image: ${DATA_IMAGE}"
echo "The prompt is 'punos>'. Useful commands: help, apps, gui, run <app>, status, stop."
echo "VNC display: 127.0.0.1:${VNC_PORT} (PUNOS_LIVE_VIEWER=0 disables the host window)."
echo "Quit QEMU with Ctrl+A, then X."

if command -v qemu-system-x86_64 >/dev/null 2>&1; then
    echo "Booting PUNos live session with native QEMU..."
    qemu-system-x86_64 \
        -machine q35 \
        -accel tcg \
        -cpu max \
        -smp 2 \
        -m 512M \
        -kernel "${KERNEL_IMAGE}" \
        -initrd "${INITRAMFS_IMAGE}" \
        -append "${KERNEL_COMMAND_LINE}" \
        -drive "file=${DATA_IMAGE},format=raw,if=virtio" \
        -device virtio-gpu-pci \
        -device virtio-tablet-pci \
        -device virtio-keyboard-pci \
        -display "vnc=127.0.0.1:${VNC_DISPLAY}" \
        -serial mon:stdio \
        -no-reboot
elif command -v docker >/dev/null 2>&1 &&
     docker image inspect "${DOCKER_IMAGE}" >/dev/null 2>&1; then
    echo "Booting PUNos live session with Docker (${DOCKER_IMAGE})..."
    docker run --rm -it --name "punos-live-$$" \
        --network host \
        -v "${SYSTEM_DIR}:/punos:ro" \
        -v "${DATA_DIR}:/dataimg" \
        "${DOCKER_IMAGE}" \
        qemu-system-x86_64 \
        -machine q35 \
        -accel tcg \
        -cpu max \
        -smp 2 \
        -m 512M \
        -kernel /punos/linux-build/arch/x86/boot/bzImage \
        -initrd /punos/images/punos-initramfs.cpio.gz \
        -append "${KERNEL_COMMAND_LINE}" \
        -drive "file=/dataimg/${DATA_NAME},format=raw,if=virtio" \
        -device virtio-gpu-pci \
        -device virtio-tablet-pci \
        -device virtio-keyboard-pci \
        -display "vnc=127.0.0.1:${VNC_DISPLAY}" \
        -serial mon:stdio \
        -no-reboot
else
    echo "Neither qemu-system-x86_64 nor the Docker image ${DOCKER_IMAGE} is available." >&2
    exit 1
fi
