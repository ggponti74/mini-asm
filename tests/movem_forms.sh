#!/bin/sh
# MOVEM supports register-list transfers with direction-specific addressing modes.
ASM=${1:-./mini-asm}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/mini-asm-movem.XXXXXX") || exit 2
trap 'rm -rf "$TMP"' EXIT
pass=0
fail=0

for target in x86 arm; do
    for insn in \
        'MOVEM.W D0-D3/A0,(A7)' \
        'MOVEM.L D0-D3/A0,-(A7)' \
        'MOVEM.W (A7),D0-D3/A0' \
        'MOVEM.L (A7)+,D0-D3/A0' \\
        'MOVEM.W D0/D2/A1/A3,8(A7)' \\
        'MOVEM.L D0-D3,8(A7)' \\
        'MOVEM.W 8(A7),D0/D2/A1/A3' \\
        'MOVEM.L 8(A7),D0-D3' \\
        'MOVEM.W D5,(A7)' \\
        'MOVEM.L (A7),A6'; do
        printf '%s\n' "$insn" > "$TMP/legal.asm"
        if "$ASM" -t "$target" -o "$TMP/legal.bin" "$TMP/legal.asm" >/dev/null 2>&1; then
            pass=$((pass + 1))
        else
            echo "FAIL   $target accepts $insn"
            fail=$((fail + 1))
        fi
    done

    for insn in \
        'MOVEM.L D0-D3,(A0)+' \
        'MOVEM.L -(A0),D0-D3' \
        'MOVEM.L D0-D3/A0,-(A0)' \
        'MOVEM.L (A0)+,D0-D3/A0' \
        'MOVEM.L D0-D3,D4' \\
        'MOVEM.B D0-D3,(A7)' \\
        'MOVEM.B (A7),D0-D3'; do
        printf '%s\n' "$insn" > "$TMP/invalid.asm"
        if "$ASM" -t "$target" -o "$TMP/invalid.bin" "$TMP/invalid.asm" >/dev/null 2>&1; then
            echo "FAIL   $target rejects invalid MOVEM form: $insn"
            fail=$((fail + 1))
        else
            pass=$((pass + 1))
        fi
    done
done

echo "$pass ok, $fail failed"
[ "$fail" -eq 0 ]
