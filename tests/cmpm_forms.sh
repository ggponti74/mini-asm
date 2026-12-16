#!/bin/sh
# CMPM is supported by both the x86 and ARM output backends.
ASM=${1:-./mini-asm}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/mini-asm-cmpm.XXXXXX") || exit 2
trap 'rm -rf "$TMP"' EXIT
pass=0
fail=0

for target in x86 arm; do
    for size in B W L; do
        printf 'CMPM.%s (A0)+,(A1)+\n' "$size" > "$TMP/legal.asm"
        if "$ASM" -t "$target" -o "$TMP/legal.bin" "$TMP/legal.asm" >/dev/null 2>&1; then
            pass=$((pass + 1))
        else
            echo "FAIL   $target CMPM.$size accepts post-increment address registers"
            fail=$((fail + 1))
        fi
    done
done

for bad in 'CMPM.B D0,D1' 'CMPM.W (A0),(A1)' 'CMPM.L -(A0),-(A1)' 'CMPM.W (A0)+,D1'; do
    printf '%s\n' "$bad" > "$TMP/invalid.asm"
    if "$ASM" -t x86 -o "$TMP/invalid.bin" "$TMP/invalid.asm" >/dev/null 2>&1; then
        echo "FAIL   rejects invalid CMPM operands: $bad"
        fail=$((fail + 1))
    else
        pass=$((pass + 1))
    fi
done

echo "$pass ok, $fail failed"
[ "$fail" -eq 0 ]
