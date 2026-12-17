#!/bin/sh
# TAS byte test-and-set forms and operand restrictions on both backends.
ASM=${1:-./mini-asm}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/mini-asm-tas.XXXXXX") || exit 2
trap 'rm -rf "$TMP"' EXIT
pass=0
fail=0

for target in x86 arm; do
    for insn in \
        'TAS D0' \
        'TAS.B D7' \
        'TAS (A0)' \
        'TAS.B (A0)+' \
        'TAS -(A1)' \
        'TAS 127(A2)' \
        'TAS -128(A3)'; do
        printf '%s\n' "$insn" > "$TMP/legal.asm"
        if "$ASM" -t "$target" -o "$TMP/legal.bin" "$TMP/legal.asm" >/dev/null 2>&1; then
            pass=$((pass + 1))
        else
            echo "FAIL   $target accepts $insn"
            fail=$((fail + 1))
        fi
    done

    for insn in \
        'TAS.W D0' \
        'TAS.L D0' \
        'TAS A0' \
        'TAS #1' \
        'TAS.B #$80' \
        'TAS 0(A0),D0'; do
        printf '%s\n' "$insn" > "$TMP/invalid.asm"
        if "$ASM" -t "$target" -o "$TMP/invalid.bin" "$TMP/invalid.asm" >/dev/null 2>&1; then
            echo "FAIL   $target rejects invalid TAS form: $insn"
            fail=$((fail + 1))
        else
            pass=$((pass + 1))
        fi
    done
done

echo "$pass ok, $fail failed"
[ "$fail" -eq 0 ]
