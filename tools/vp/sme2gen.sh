#!/bin/sh
# sme2gen.sh SAIL_ARM_DIR - regenerate src/vp/a64sme2dec.inc (the SME2 decode
# tables, operation families and flags) and src/vp/a64sme2par.inc (the
# parameters of each encoding) from the decode pseudocode of the Armv9.4-A
# Sail specification: SAIL_ARM_DIR is a checkout of
# https://github.com/rems-project/sail-arm (BSD 3-Clause Clear, see
# src/vp/SAIL-ARM-LICENSE). Only the decode clauses and decode functions are
# read; the execute semantics in src/vp/a64sme2.inc are written by hand.
set -e
S="$1/arm-v9.4-a/src"
T="$(dirname "$0")"
V="$T/../../src/vp"
W="$(mktemp -d)"
python3 -I "$T/sme2_extract.py" "$S/instrs64_sme.sail" "$W/sme.json" >/dev/null
python3 -I "$T/sme2_extract.py" "$S/instrs64_sve.sail" "$W/sve.json" >/dev/null
python3 -I "$T/sme2_tables.py" "$W/sme.json" "$W/sve.json" "$V/a64sme2dec.inc"
python3 -I "$T/sme2_params.py" "$S/instrs64_sme.sail" "$S/instrs64_sve.sail" "$V/a64sme2dec.inc" "$V/a64sme2par.inc" >/dev/null
rm -rf "$W"
