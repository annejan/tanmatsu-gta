#!/usr/bin/env bash
# Catch an app that resets early: run right after app_start of a build made
# with `make ENTRY_WAIT=6000`. Waits for the P4's console, starts OpenOCD,
# attaches GDB with breakpoints on the panic and restart paths, continues,
# and prints a backtrace where it stops. Writes nothing to flash. The badge
# stays halted: badge_recover after.
set -u
ELF=${1:-build/tanmatsu-cache256/application.elf}
S=${TMPDIR:-/tmp}/rw-catch.$$
SK=$HOME/Projects/tanmatsu-skills/skills/tanmatsu/scripts
GDB=$(ls ~/.espressif/tools/riscv32-esp-elf-gdb/*/riscv32-esp-elf-gdb/bin/riscv32-esp-elf-gdb | tail -1)
for i in $(seq 1 40); do "$SK/p4port.sh" >/dev/null 2>&1 && break; sleep 0.25; done
"$SK/p4jtag.sh" >"$S.ocd" 2>&1 & OCD=$!
for i in $(seq 1 40); do grep -q 'Listening on port 3333' "$S.ocd" 2>/dev/null && break; sleep 0.25; done
timeout 60 "$GDB" -q -batch -ex 'set pagination off' -ex 'target extended-remote :3333' \
    -ex 'monitor halt' -ex 'bt 3' \
    -ex 'hbreak esp_panic_handler' -ex 'hbreak esp_restart_noos' -ex 'hbreak abort' \
    -ex 'continue' \
    -ex 'thread apply all bt 30' -ex 'info registers pc ra sp mcause mepc mtval' \
    -ex 'p/x *(int(*)[16])$sp' -ex 'detach' "$ELF" 2>&1 | grep -v '^warning'
kill $OCD 2>/dev/null; wait $OCD 2>/dev/null
tail -5 "$S.ocd"; rm -f "$S.ocd"
