#!/bin/sh
# Host simulation of clk-x2000.c's CPU clock code (NebulaOS 1.0.6 CPU speed).
# Builds sim.c twice - the code of a reference commit (default 1131814a, the
# boot-time change only) and the working tree - and checks that the boot path
# writes the same registers in every scenario (and prints the same lines,
# except the reworded "APLL did not lock" error), then runs the run-time
# checks of /proc/nebulaos_cpu_mhz (sim-new runtime). Needs cc and git.
# usage: run.sh [reference-commit]
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
KTREE=$(cd "$HERE/../../../.." && pwd)
SRC=module_drivers/drivers/clk/ingenic-v2/clk-x2000.c
REF=${1:-1131814a}
W=$(mktemp -d "${TMPDIR:-/tmp}/clk-x2000-sim.XXXXXX")
trap 'rm -rf "$W"' EXIT
section() { awk '/^#define NEBULAOS_CPU_MHZ_DEFAULT/{p=1} /^\/\* Register x2000 clocks. \*\//{p=0} p'; }
git -C "$KTREE" show "$REF:kernel/kernel-6.6/$SRC" | section > "$W/old-section.c"
section < "$KTREE/$SRC" > "$W/new-section.c"
cp "$HERE/sim.c" "$HERE/cpm_offsets.h" "$W/"
for v in OLD NEW; do
	cc -std=gnu11 -Wall -Werror -Wno-unused-function -Wno-pointer-arith -D$v \
		-o "$W/sim-$v" "$W/sim.c"
done
fail=0
for s in 912 960 1200 0 1000 i2s msc ahb ddr mpll busy nolock; do
	"$W/sim-OLD" boot "$s" > "$W/old"
	"$W/sim-NEW" boot "$s" > "$W/new"
	if [ "$s" = nolock ]; then
		grep -v '^nebulaos-cpuclk' "$W/old" > "$W/old.r"; mv "$W/old.r" "$W/old"
		grep -v '^nebulaos-cpuclk' "$W/new" > "$W/new.r"; mv "$W/new.r" "$W/new"
	fi
	if cmp -s "$W/old" "$W/new"; then
		echo "boot $s: same as $REF ($(grep -c '^W' "$W/new") register writes)"
	else
		echo "boot $s: DIFFERS from $REF"; diff "$W/old" "$W/new" || true; fail=1
	fi
done
"$W/sim-NEW" runtime || fail=1
exit $fail
