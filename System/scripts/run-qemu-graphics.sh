#!/usr/bin/env bash

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
SYSTEM_DIR="$(cd -- "${SCRIPT_DIR}/.." && pwd)"
KERNEL_IMAGE="${PUNOS_KERNEL_IMAGE:-${SYSTEM_DIR}/linux-build/arch/x86/boot/bzImage}"
INITRAMFS_IMAGE="${PUNOS_INITRAMFS_IMAGE:-${SYSTEM_DIR}/images/punos-initramfs.cpio.gz}"
OUTPUT_DIR="${PUNOS_GUI_OUTPUT_DIR:-${SYSTEM_DIR}/images}"
DOCKER_IMAGE="${PUNOS_DOCKER_IMAGE:-punos-qemu}"
WAIT_TICKS="${PUNOS_GUI_WAIT_TICKS:-120}"

for command_name in debugfs e2fsck mkfs.ext4 truncate; do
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

mkdir -p "${OUTPUT_DIR}"
WORK_DIR="$(mktemp -d "${TMPDIR:-/tmp}/punos-gui.XXXXXX")"
cleanup() {
    rm -rf "${WORK_DIR}"
}
trap cleanup EXIT

if [[ -n "${PUNOS_GUI_DATA_IMAGE:-}" ]]; then
    mkdir -p "$(dirname -- "${PUNOS_GUI_DATA_IMAGE}")"
    DATA_DIR="$(cd -- "$(dirname -- "${PUNOS_GUI_DATA_IMAGE}")" && pwd)"
    DATA_IMAGE="${DATA_DIR}/$(basename -- "${PUNOS_GUI_DATA_IMAGE}")"
else
    DATA_IMAGE="${WORK_DIR}/data.img"
    DATA_DIR="${WORK_DIR}"
fi
DATA_NAME="$(basename -- "${DATA_IMAGE}")"
if [[ ! -f "${DATA_IMAGE}" ]]; then
    truncate -s 64M "${DATA_IMAGE}"
    mkfs.ext4 -F -q "${DATA_IMAGE}"
else
    # Recover a data image left by an interrupted previous run before boot.
    e2fsck -fy "${DATA_IMAGE}" >/dev/null 2>&1 || true
fi

LOG="${WORK_DIR}/qemu.log"
SERIAL_LOG="${OUTPUT_DIR}/punos-gui-qemu.log"
echo "PUNos GUI data image: ${DATA_IMAGE}"

# QEMU's serial stdio reads this FIFO; fd 3 keeps both ends open so the guest
# console never sees EOF while the script sends shell commands.
SERIAL_INPUT="${WORK_DIR}/serial.in"
mkfifo "${SERIAL_INPUT}"
exec 3<>"${SERIAL_INPUT}"
GUI_COMMAND_SENT=0

first_line() {
    grep -an -m 1 -F -- "$1" "${LOG}" 2>/dev/null | cut -d: -f1 || true
}

send_gui_command() {
    if [[ "${GUI_COMMAND_SENT}" == 0 ]] &&
       grep -aq -F "PUNos shell: ready" "${LOG}" 2>/dev/null; then
        printf 'gui\n' >&3
        GUI_COMMAND_SENT=1
        echo "PUNos shell: sent 'gui' command"
    fi
}

wait_for_frame() {
    local pid="$1"
    local tick
    local ready_line launch_line camera_line capture_line

    for ((tick = 0; tick < WAIT_TICKS; ++tick)); do
        send_gui_command
        ready_line="$(first_line "PUNos shell: ready")"
        launch_line="$(first_line "PUNos shell: launched system-panel (instance")"
        camera_line="$(first_line "PUNos panel: camera frame presented")"
        capture_line="$(first_line "PUNos graphics: capture complete")"
        if [[ -n "${ready_line}" && -n "${launch_line}" &&
              -n "${camera_line}" && -n "${capture_line}" ]] &&
           (( launch_line > ready_line && camera_line > launch_line &&
              capture_line > camera_line )); then
            # Wait for a complete capture produced after the camera frame
            # was confirmed presented, then let the guest flush it.
            sleep 1
            return 0
        fi
        if ! kill -0 "${pid}" 2>/dev/null; then
            return 0
        fi
        sleep 0.5
    done
}

if command -v qemu-system-x86_64 >/dev/null 2>&1; then
    echo "Booting PUNos GUI profile with native QEMU..."
    qemu-system-x86_64 \
        -machine q35 \
        -accel tcg \
        -cpu max \
        -smp 2 \
        -m 512M \
        -kernel "${KERNEL_IMAGE}" \
        -initrd "${INITRAMFS_IMAGE}" \
        -append 'console=ttyS0,115200 earlyprintk=serial,ttyS0,115200 rdinit=/init panic=-1 loglevel=6 punos.data=/dev/vda' \
        -drive "file=${DATA_IMAGE},format=raw,if=virtio" \
        -device virtio-gpu-pci \
        -device virtio-tablet-pci \
        -device virtio-keyboard-pci \
        -display none \
        -serial stdio \
        -no-reboot <"${SERIAL_INPUT}" >"${LOG}" 2>&1 &
    QEMU_PID=$!
    wait_for_frame "${QEMU_PID}"
    kill "${QEMU_PID}" 2>/dev/null || true
    wait "${QEMU_PID}" 2>/dev/null || true
elif command -v docker >/dev/null 2>&1 &&
     docker image inspect "${DOCKER_IMAGE}" >/dev/null 2>&1; then
    echo "Booting PUNos GUI profile with Docker (${DOCKER_IMAGE})..."
    CONTAINER_NAME="punos-gui-$$"
    DOCKER_MOUNTS=(-v "${SYSTEM_DIR}:/punos:ro" -v "${WORK_DIR}:/out")
    DOCKER_DATA_PATH="/out/data.img"
    if [[ "${DATA_DIR}" != "${WORK_DIR}" ]]; then
        DOCKER_MOUNTS+=(-v "${DATA_DIR}:/dataimg")
        DOCKER_DATA_PATH="/dataimg/${DATA_NAME}"
    fi
    docker run --rm -i --name "${CONTAINER_NAME}" \
        "${DOCKER_MOUNTS[@]}" \
        "${DOCKER_IMAGE}" \
        qemu-system-x86_64 \
        -machine q35 \
        -accel tcg \
        -cpu max \
        -smp 2 \
        -m 512M \
        -kernel /punos/linux-build/arch/x86/boot/bzImage \
        -initrd /punos/images/punos-initramfs.cpio.gz \
        -append 'console=ttyS0,115200 earlyprintk=serial,ttyS0,115200 rdinit=/init panic=-1 loglevel=6 punos.data=/dev/vda' \
        -drive "file=${DOCKER_DATA_PATH},format=raw,if=virtio" \
        -device virtio-gpu-pci \
        -device virtio-tablet-pci \
        -device virtio-keyboard-pci \
        -display none \
        -serial stdio \
        -no-reboot <"${SERIAL_INPUT}" >"${LOG}" 2>&1 &
    DOCKER_PID=$!
    wait_for_frame "${DOCKER_PID}"
    docker rm -f "${CONTAINER_NAME}" >/dev/null 2>&1 || true
    wait "${DOCKER_PID}" 2>/dev/null || true
else
    echo "Neither qemu-system-x86_64 nor the Docker image ${DOCKER_IMAGE} is available." >&2
    exit 1
fi

cp "${LOG}" "${SERIAL_LOG}" 2>/dev/null || true
if ! grep -aq -F "PUNos shell: ready" "${LOG}"; then
    echo "PUNos shell did not become ready. Serial log: ${SERIAL_LOG}" >&2
    tail -60 "${LOG}" >&2
    exit 1
fi
if ! grep -aq -F "PUNos shell: launched system-panel (instance" "${LOG}"; then
    echo "PUNos shell did not launch system-panel. Serial log: ${SERIAL_LOG}" >&2
    tail -60 "${LOG}" >&2
    exit 1
fi
if ! grep -aq -F "PUNos panel: camera frame presented" "${LOG}"; then
    echo "PUNos did not present a panel camera frame. Serial log: ${SERIAL_LOG}" >&2
    tail -60 "${LOG}" >&2
    exit 1
fi
if ! grep -aq -F "PUNos graphics: capture complete" "${LOG}"; then
    echo "PUNos did not reach the GUI frame. Serial log: ${SERIAL_LOG}" >&2
    tail -40 "${LOG}" >&2
    exit 1
fi

# QEMU is stopped without a clean unmount, so repair the data image before
# extracting the capture with debugfs.
e2fsck -fy "${DATA_IMAGE}" >/dev/null 2>&1 || true
debugfs -R "dump /punos.ppm ${WORK_DIR}/frame.ppm" "${DATA_IMAGE}" \
    >/dev/null 2>&1 || true
if [[ ! -s "${WORK_DIR}/frame.ppm" ]]; then
    echo "The boot completed but no frame was captured at /data/punos.ppm." >&2
    exit 1
fi

PPM_OUT="${OUTPUT_DIR}/punos-ui.ppm"
PNG_OUT="${OUTPUT_DIR}/punos-ui.png"
cp "${WORK_DIR}/frame.ppm" "${PPM_OUT}"

if command -v magick >/dev/null 2>&1; then
    magick "${PPM_OUT}" "${PNG_OUT}"
elif command -v pnmtopng >/dev/null 2>&1; then
    pnmtopng "${PPM_OUT}" >"${PNG_OUT}"
else
    echo "Frame captured at ${PPM_OUT}."
    echo "Install ImageMagick or netpbm to convert it to PNG."
    exit 0
fi

echo "PUNos GUI frame captured: ${PNG_OUT}"
if [[ "${PUNOS_GUI_NO_VIEW:-0}" != "1" ]] &&
   command -v imv >/dev/null 2>&1 &&
   [[ -n "${WAYLAND_DISPLAY:-}${DISPLAY:-}" ]]; then
    setsid imv "${PNG_OUT}" >/dev/null 2>&1 </dev/null &
    echo "Opened ${PNG_OUT} in imv."
fi
