#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# One-shot smoke test for chardev_demo:
#   insmod -> wait for /dev/chardev_demo (mknod fallback) -> userspace tests
#   -> rmmod (always, via trap)
#
# Usage: sudo ./test.sh        (expects `make` to have run first)

set -uo pipefail

cd "$(dirname "$0")"

MOD=chardev_demo
DEV=/dev/${MOD}
TEST=./tests/test_chardev

if [ "$(id -u)" -ne 0 ]; then
	echo "test.sh must run as root (insmod/rmmod need it)" >&2
	exit 1
fi

if [ ! -f "${MOD}.ko" ] || [ ! -x "$TEST" ]; then
	echo "build artifacts missing, run 'make' first" >&2
	exit 1
fi

cleanup() {
	rmmod "$MOD" 2>/dev/null || true
}
trap cleanup EXIT

# Start from a clean slate if a previous run left the module loaded.
if grep -q "^${MOD} " /proc/modules; then
	rmmod "$MOD" || { echo "cannot unload existing $MOD" >&2; exit 1; }
fi

echo "== kernel: $(uname -r) =="
echo "== insmod ${MOD}.ko =="
if ! insmod "${MOD}.ko"; then
	echo "insmod failed" >&2
	sudo dmesg 2>/dev/null | tail -n 5 || dmesg | tail -n 5 || true
	exit 1
fi

# udev normally creates the node within a few hundred milliseconds.
for _ in $(seq 1 50); do
	[ -c "$DEV" ] && break
	sleep 0.1
done

if [ ! -c "$DEV" ]; then
	# Fallback for systems without udev: create the node by hand.
	MAJOR=$(awk -v name="$MOD" '$2 == name { print $1 }' /proc/devices)
	if [ -z "${MAJOR:-}" ]; then
		echo "$MOD not found in /proc/devices" >&2
		exit 1
	fi
	echo "udev did not create $DEV; falling back to mknod (major=$MAJOR)"
	mknod "$DEV" c "$MAJOR" 0 || exit 1
fi

ls -l "$DEV"
echo "== userspace tests =="
"$TEST" "$DEV"
rc=$?

echo "== dmesg tail =="
dmesg 2>/dev/null | tail -n 5 || sudo dmesg | tail -n 5 || true

if [ "$rc" -eq 0 ]; then
	echo "RESULT: PASS"
else
	echo "RESULT: FAIL (exit $rc)"
fi
exit "$rc"
