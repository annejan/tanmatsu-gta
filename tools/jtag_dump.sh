#!/usr/bin/env bash
# Halt both P4 cores of a hung app over JTAG, print each core's registers and
# the top of its stack, then resume. Writes nothing. Run from the project
# folder in debug mode, under a badge claim. Uses the tanmatsu skill's p4jtag.sh.
set -eu
J="${P4JTAG:-$HOME/Projects/tanmatsu-skills/skills/tanmatsu/scripts/p4jtag.sh}"
dump() {
    echo "-c" "targets esp32p4.hp.$1"
    for r in pc ra sp gp tp a0 a1 s0 mcause mepc mtval mstatus; do
        echo "-c" "echo \"$1 $r [lindex [reg $r] 2]\""
    done
    echo "-c" "catch {echo \"$1 stack [read_memory [lindex [reg sp] 2] 32 48]\"}"
}
args=(-c init -c halt)
while read -r a b; do args+=("$a" "$b"); done < <(dump cpu0; dump cpu1)
args+=(-c resume -c "targets esp32p4.hp.cpu0" -c "catch {resume}" -c shutdown)
"$J" "${args[@]}" 2>&1 | grep -E '^cpu[01] ' || true
