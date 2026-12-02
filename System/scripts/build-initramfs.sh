#!/usr/bin/env bash

set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
SYSTEM_DIR="$(cd -- "${SCRIPT_DIR}/.." && pwd)"
BOOT_DIR="${SYSTEM_DIR}/Boot"
ROOTFS_DIR="${SYSTEM_DIR}/rootfs"
IMAGES_DIR="${SYSTEM_DIR}/images"
ARCHIVE_PATH="${IMAGES_DIR}/punos-initramfs.cpio.gz"

# The networked image is opt-in. Its local broker catalog and client config
# contain application credentials, so keep its archive private.
NETBRO_CONFIG="${PUNOS_NETBRO_CONFIG:-}"
MSGSERV="${PUNOS_MSGSERV:-}"
if [[ -n "${NETBRO_CONFIG}" || -n "${MSGSERV}" ]]; then
    if [[ ! -f "${NETBRO_CONFIG}" || ! -f "${MSGSERV}" ]]; then
        echo "Set both PUNOS_NETBRO_CONFIG and PUNOS_MSGSERV to existing files." >&2
        exit 1
    fi
    ARCHIVE_PATH="${IMAGES_DIR}/punos-netbro-initramfs.cpio.gz"
fi

for command_name in cpio find grep gzip install make nm readelf sort touch; do
    if ! command -v "${command_name}" >/dev/null 2>&1; then
        echo "Required command is not installed: ${command_name}" >&2
        exit 1
    fi
done

make --directory "${BOOT_DIR}" all
make --directory "${SYSTEM_DIR}/SystemServices/netbro-client" all

# Self-tests run by the initserv smoke-test stub: "<built file>:<name in /punos/bin>".
SELF_TESTS=(
    "NativeRuntime/SyscallWrappers/build/full_wrappers_runtime:syscall-selftest"
    "SystemLibs/libcore/build/core_runtime:libcore-selftest"
    "SystemLibs/libmath/build/math_runtime:libmath-selftest"
    "SystemLibs/libmem/build/memory_runtime:libmem-selftest"
    "SystemLibs/libstr/build/string_runtime:libstr-selftest"
    "SystemLibs/libfile/build/file_runtime:libfile-selftest"
    "SystemLibs/libtime/build/time_runtime:libtime-selftest"
    "SystemLibs/libprocess/build/process_runtime:libprocess-selftest"
    "SystemLibs/libthread/build/thread_runtime:libthread-selftest"
    "SystemLibs/libsync/build/sync_runtime:libsync-selftest"
    "SystemLibs/libeventloop/build/eventloop_runtime:libeventloop-selftest"
    "SystemLibs/libinputdevice/build/input_device_runtime:libinputdevice-selftest"
    "SystemLibs/libv4l2/build/v4l2_runtime:libv4l2-selftest"
    "SpecialLibs/ipclib/build/ipc_runtime:ipc-selftest"
    "SpecialLibs/loglib/build/log_runtime:log-selftest"
    "SpecialLibs/inputlib/build/input_runtime:input-selftest"
    "SpecialLibs/camlib/build/camera_runtime:camera-selftest"
)

verify_elf() {
    local executable="$1"

    if ! readelf --file-header "${executable}" | grep -q \
        'Machine:.*Advanced Micro Devices X86-64'; then
        echo "Not a Linux x86_64 ELF: ${executable}" >&2
        exit 1
    fi
    if readelf --program-headers "${executable}" | grep -q 'INTERP'; then
        echo "ELF contains a forbidden PT_INTERP segment: ${executable}" >&2
        exit 1
    fi
    if nm --undefined-only "${executable}" | grep -q .; then
        echo "ELF contains unresolved symbols: ${executable}" >&2
        exit 1
    fi
}

if [[ -n "${MSGSERV}" ]]; then
    verify_elf "${MSGSERV}"
fi
verify_elf "${SYSTEM_DIR}/SystemServices/netbro-client/build/netbro-client"
verify_elf "${BOOT_DIR}/build/init"
verify_elf "${BOOT_DIR}/build/initserv"
for self_test in "${SELF_TESTS[@]}"; do
    verify_elf "${SYSTEM_DIR}/${self_test%%:*}"
done

mkdir -p "${ROOTFS_DIR}" "${IMAGES_DIR}"
find "${ROOTFS_DIR}" -mindepth 1 -delete
chmod 0755 "${ROOTFS_DIR}"

install -d -m 0755 \
    "${ROOTFS_DIR}/dev" \
    "${ROOTFS_DIR}/run" \
    "${ROOTFS_DIR}/punos" \
    "${ROOTFS_DIR}/punos/bin" \
    "${ROOTFS_DIR}/punos/apps" \
    "${ROOTFS_DIR}/punos/config" \
    "${ROOTFS_DIR}/var" \
    "${ROOTFS_DIR}/var/log" \
    "${ROOTFS_DIR}/var/log/punos"
install -d -m 0555 "${ROOTFS_DIR}/proc" "${ROOTFS_DIR}/sys"
install -d -m 01777 "${ROOTFS_DIR}/tmp"
install -m 0755 "${SYSTEM_DIR}/SystemServices/netbro-client/build/netbro-client" "${ROOTFS_DIR}/punos/bin/netbro-client"
install -m 0755 "${BOOT_DIR}/build/init" "${ROOTFS_DIR}/init"
install -m 0755 "${BOOT_DIR}/build/initserv" \
    "${ROOTFS_DIR}/punos/bin/initserv"
for self_test in "${SELF_TESTS[@]}"; do
    install -m 0755 "${SYSTEM_DIR}/${self_test%%:*}" \
        "${ROOTFS_DIR}/punos/bin/${self_test##*:}"
done

if [[ -n "${NETBRO_CONFIG}" ]]; then
    # The generator in Brouk emits the exact environment entry on line 3.
    python3 - "${NETBRO_CONFIG}" <<'PY_CONFIG'
import ipaddress
import pathlib
import re
import sys

lines = pathlib.Path(sys.argv[1]).read_bytes().split(b'\n')
if lines and lines[-1] == b'':
    lines.pop()
try:
    if len(lines) != 3:
        raise ValueError
    ipaddress.IPv4Address(lines[0].decode('ascii'))
    if not re.fullmatch(rb'[1-9][0-9]{0,4}', lines[1]) or int(lines[1]) > 65535:
        raise ValueError
    if not re.fullmatch(rb'PUNOS_MSG_SECRET=[0-9a-f]{64}', lines[2]):
        raise ValueError
except (UnicodeError, ValueError):
    sys.exit('Invalid client config. Expected IPv4, port, and generated environment entry on three lines.')
PY_CONFIG
    install -m 0700 "${MSGSERV}" "${ROOTFS_DIR}/punos/bin/msgserv"
    install -m 0600 "${NETBRO_CONFIG}" "${ROOTFS_DIR}/punos/config/netbro-client.conf"
    install -m 0600 /dev/null "${ARCHIVE_PATH}.part"
fi

# Normalize mtimes and archive order. cpio records uid/gid as root explicitly.
find "${ROOTFS_DIR}" -exec touch --no-dereference --date=@0 {} +
(
    cd "${ROOTFS_DIR}"
    find . -print0 \
        | sort --zero-terminated \
        | cpio --null --create --format=newc --reproducible --owner=0:0 \
        | gzip --no-name --best > "${ARCHIVE_PATH}.part"
)
mv "${ARCHIVE_PATH}.part" "${ARCHIVE_PATH}"

echo "PUNos initramfs is ready: ${ARCHIVE_PATH}"
echo "Staging rootfs: ${ROOTFS_DIR}"
