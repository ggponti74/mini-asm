#!/bin/sh
# MOVEP word/long transfers and operand restrictions on both output backends.
ASM=\${1:-./mini-asm}
TMP=$(mktemp -d "\${TMPDIR:-/tmp}/mini-asm-movep.XXXXXX") || exit 2
trap 'rm -rf "$TMP"' EXIT
pass=0
fail=0

for target in x86 arm; do
    for insn in \
        'MOVEP.W D0,0(A0)' \
        'MOVEP.W 0(A0),D0' \
        'MOVEP.L D7,-128(A7)' \
        'MOVEP.L 127(A1),D6' \
        'MOVEP.W D2,2(A3)' \
        'MOVEP.L 2(A3),D2' \
        'MOVEP.W D1,32767(A2)' \
        'MOVEP.L -32768(A4),D5'; do
        printf '%s\n' "$insn" > "$TMP/legal.asm"
        if "$ASM" -t "$target" -o "$TMP/legal.bin" "$TMP/legal.asm" >/dev/null 2>&1; then
            pass=$((pass + 1))
        else
            echo "FAIL   $target accepts $insn"
            fail=$((fail + 1))
        fi
    done

    for insn in \
        'MOVEP.B D0,0(A0)' \
        'MOVEP.W A0,0(A1)' \
        'MOVEP.L D0,(A0)' \
        'MOVEP.W 0(A0),0(A1)' \
        'MOVEP.W #1,0(A0)'; do
        printf '%s\n' "$insn" > "$TMP/invalid.asm"
        if "$ASM" -t "$target" -o "$TMP/invalid.bin" "$TMP/invalid.asm" >/dev/null 2>&1; then
            echo "FAIL   $target rejects invalid MOVEP form: $insn"
            fail=$((fail + 1))
        else
            pass=$((pass + 1))
        fi
    done
done

echo "$pass ok, $fail failed"
[ "$fail" -eq 0 ]
