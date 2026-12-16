#!/bin/sh
# MOVEA is the explicit 68K spelling of MOVE to an address register.
ASM=${1:-./mini-asm}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/mini-asm-movea.XXXXXX") || exit 2
trap 'rm -rf "$TMP"' EXIT
pass=0
fail=0

cat > "$TMP/move.asm" <<'EOF'
MOVE.W #$1234,A0
MOVE.L #$12345678,A1
MOVE.W D0,A2
MOVE.L (A0),A3
EOF
cat > "$TMP/movea.asm" <<'EOF'
MOVEA.W #$1234,A0
MOVEA.L #$12345678,A1
MOVEA.W D0,A2
MOVEA.L (A0),A3
EOF

for target in x86 arm; do
    if ! "$ASM" -t "$target" -o "$TMP/move-$target.bin" "$TMP/move.asm" >/dev/null 2>&1; then
        echo "FAIL   $target MOVE reference forms assemble"
        fail=$((fail + 1))
        continue
    fi
    if ! "$ASM" -t "$target" -o "$TMP/movea-$target.bin" "$TMP/movea.asm" >/dev/null 2>&1; then
        echo "FAIL   $target MOVEA forms assemble"
        fail=$((fail + 1))
        continue
    fi
    if cmp -s "$TMP/move-$target.bin" "$TMP/movea-$target.bin"; then
        pass=$((pass + 1))
    else
        echo "FAIL   $target MOVEA encodes identically to MOVE to An"
        fail=$((fail + 1))
    fi
done

printf 'MOVEA.B #1,A0\n' > "$TMP/invalid.asm"
if "$ASM" -t x86 -o "$TMP/invalid.bin" "$TMP/invalid.asm" >/dev/null 2>&1; then
    echo "FAIL   MOVEA rejects byte size"
    fail=$((fail + 1))
else
    pass=$((pass + 1))
fi

printf 'MOVEA.W #1,D0\n' > "$TMP/invalid.asm"
if "$ASM" -t x86 -o "$TMP/invalid.bin" "$TMP/invalid.asm" >/dev/null 2>&1; then
    echo "FAIL   MOVEA requires an address-register destination"
    fail=$((fail + 1))
else
    pass=$((pass + 1))
fi

echo "$pass ok, $fail failed"
[ "$fail" -eq 0 ]
