#!/bin/bash
# Regression for reporting only; no Apple kernel or emulator is run here.
set -euo pipefail
B=${1:-"$(cd "$(dirname "$0")" && pwd)/boot-xnu.sh"}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
touch "$tmp/kernel"
cat > "$tmp/launcher" <<'MOCK'
#!/bin/bash
startup() { printf 'kernel_startup_initialize_upto[17, rank -1]: 0xffffff8000c81ab2(0)\r\n'; }
limit() { echo 'mvplat: stopped at cycle 20000000000 (-max-cycles)'; }
case "$SCENARIO" in
  empty) exit 0 ;;
  host-error) echo 'mvplat: cannot open kernel'; exit 42 ;;
  banner-only) echo 'Darwin Kernel Version 24.6.0'; exit 0 ;;
  panic-only) echo 'panic(cpu 0 caller 0xffffff8000ba33ed): driver absent'; exit 0 ;;
  kernel) startup ;;
  bounded) startup; limit; exit 4 ;;
  unaccounted-four) startup; exit 4 ;;
  crash) startup; exit 139 ;;
  historical) echo 'Darwin Kernel Version 24.6.0'; echo 'panic(cpu 0 caller 0xffffff8000ba33ed): driver absent'; limit; exit 4 ;;
  mixed) if [ -n "${MVPLAT_X86_NOJIT:-}" ]; then exit 42; else startup; fi ;;
  both) startup ;;
  *) exit 99 ;;
esac
MOCK
chmod +x "$tmp/launcher"
check() {
  want=$1; case_name=$2; one=$3; rc=0
  SCENARIO=$case_name XNU_ONE=$one bash "$B" "$tmp/launcher" "$tmp/kernel" "$tmp/out-$case_name" > "$tmp/result" 2>&1 || rc=$?
  if [ "$rc" -ne "$want" ]; then cat "$tmp/result"; echo "unexpected status $rc for $case_name, wanted $want" >&2; exit 1; fi
  if [ "$want" -eq 0 ]; then grep -q 'OS boot not verified' "$tmp/result"; fi
}
check 1 empty 1
check 1 host-error 1
check 1 banner-only 1
check 1 panic-only 1
check 0 kernel 1
check 0 bounded 1
check 1 unaccounted-four 1
check 1 crash 1
check 0 historical 1
check 1 mixed ''
check 0 both ''
echo 'XNU probe verdict: 11/11 synthetic controls'
