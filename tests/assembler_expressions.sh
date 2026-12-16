#!/bin/sh
set -eu

ASM=${1:-./mini-asm}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
pass=0
fail=0

check_bytes() {
    name=$1
    target=$2
    source=$3
    expected=$4
    printf '%s\n' "$source" > "$TMP/source.asm"
    if "$ASM" -t "$target" -o "$TMP/out.bin" "$TMP/source.asm" >"$TMP/log" 2>&1 &&
       [ "$(od -An -v -tx1 "$TMP/out.bin" | tr -d '[:space:]')" = "$expected" ]; then
        pass=$((pass + 1))
    else
        echo "FAIL   $name"
        sed 's/^/         /' "$TMP/log"
        if [ -f "$TMP/out.bin" ]; then
            echo "         got: $(od -An -v -tx1 "$TMP/out.bin" | tr -d '[:space:]')"
        fi
        echo "         expected: $expected"
        fail=$((fail + 1))
    fi
}

expect_failure() {
    name=$1
    target=$2
    source=$3
    printf '%s\n' "$source" > "$TMP/source.asm"
    if "$ASM" -t "$target" -o "$TMP/out.bin" "$TMP/source.asm" >"$TMP/log" 2>&1; then
        echo "FAIL   $name (unexpectedly assembled)"
        fail=$((fail + 1))
    else
        pass=$((pass + 1))
    fi
}

check_bytes "6501 EQU precedence, parentheses and bitwise operators" 6501 \
    'A EQU 2 + 3 * 4
B EQU (A << 1) | 3
C EQU ~0 & $FF
D EQU 17 % 5
DB A, B, C, D, (1 + 2) * 3
DW A + B
DW target + 2
target: NOP
DS (1 + 2), (1 << 4)' \
    "0e1fff02092d000b00ea101010"

check_bytes "6501 expressions resolve forward labels in pass two" 6501 \
    'DB finish - start
start: NOP
DS 2
finish: NOP' \
    "03ea0000ea"

printf 'DB target - 256\nDS 200\ntarget: NOP\n' > "$TMP/source.asm"
if "$ASM" -t 6501 -o "$TMP/out.bin" "$TMP/source.asm" >"$TMP/log" 2>&1 &&
   [ "$(od -An -N1 -tx1 "$TMP/out.bin" | tr -d '[:space:]')" = "c9" ] &&
   [ "$(wc -c < "$TMP/out.bin" | tr -d '[:space:]')" = "202" ]; then
    pass=$((pass + 1))
else
    echo "FAIL   6501 forward expression range is checked after resolution"
    sed 's/^/         /' "$TMP/log"
    fail=$((fail + 1))
fi

check_bytes "6501 ORG accepts arithmetic expressions" 6501 \
    'ORG (1 << 2)
NOP' \
    "00000000ea"

check_bytes "6501 EQU expressions use earlier labels" 6501 \
    'start: NOP
ADDR EQU start + 2
DW ADDR' \
    "ea0200"

check_bytes "Z80 expressions in EQU and data directives" z80 \
    'COUNT EQU 5 * 2
DB COUNT + 1
DW (COUNT << 2) | 3' \
    "0b2b00"


# Instruction operands share the expression evaluator used by EQU/data directives.
check_bytes "6501 immediate instruction operand expressions" 6501 \
    'BASE EQU 5
LDA #BASE+1
ADC #(BASE<<2)|3
LDX #($20-1)' \
    "a9066917a21f"

check_bytes "6501 absolute instruction operands accept forward-label expressions" 6501 \
    'LDA target+1
JMP target+2
target: NOP' \
    "ad07004c0800ea"

check_bytes "Z80 immediate instruction operand expressions" z80 \
    'BASE EQU 5
LD A,BASE+1
LD BC,(BASE<<2)|3' \
    "3e06011700"


check_bytes "6501 instruction expressions accept embedded whitespace" 6501 \
    'BASE EQU 5
LDA # (BASE + 1)
ADC # (BASE << 2) | 3
LDX # ($20 - 1)
LDA BASE + 1, X' \
    "a9066917a21fb506"

check_bytes "6501 absolute and indirect expressions accept embedded whitespace" 6501 \
    'LDA target + 1
JMP (target + 0)
target: NOP' \
    "ad07006c0600ea"

check_bytes "6501 indexed-indirect expressions accept embedded whitespace" 6501 \
    'LDA (target + 1, X)
target: NOP' \
    "a103ea"

check_bytes "6501 indirect-indexed expressions accept embedded whitespace" 6501 \
    'PTR: DB $34, $12
LDA (PTR + 0), Y' \
    "3412b100"

check_bytes "6501 indirect pointer instruction expressions" 6501 \
    'LDA (target+1,X)
target: NOP' \
    "a103ea"

check_bytes "6501 relative branches accept arithmetic label expressions" 6501 \
    'BRA target + 1
NOP
target: NOP' \
    "8003eaea"

check_bytes "6501 relative branches accept EQU and whitespace expressions" 6501 \
    'BASE EQU target + 1
BNE (BASE + 1)
NOP
target: NOP' \
    "d003eaea"

check_bytes "6501 relative branch expressions wrap at the 16-bit boundary" 6501 \
    'BRA target + 1
target: NOP' \
    "8001ea"


check_bytes "Z80 indexed displacement and forward address expressions" z80 \
    'OFFSET EQU 3
LD A,(IX+OFFSET+1)
JP target+1
target: NOP' \
    "dd7e04c3070000"

check_bytes "Z80 instruction expressions accept embedded whitespace" z80 \
    'BASE EQU 5
LD A, BASE + 1
LD BC, (BASE << 2) | 3
LD A, (IX + BASE + 1)' \
    "3e06011700dd7e06"

expect_failure "EQU rejects division by zero" 6501 'BAD EQU 10 / 0'
expect_failure "EQU rejects undefined constants" 6501 'BAD EQU MISSING + 1'
expect_failure "data expressions reject undefined symbols" 6501 'DB MISSING + 1'
expect_failure "data expressions reject unmatched parentheses" 6501 'DB (1 + 2'
expect_failure "data expressions reject trailing operators" 6501 'DB 1 +'
expect_failure "EQU rejects signed 32-bit overflow" 6501 'BAD EQU 2147483647 + 1'
expect_failure "data expressions reject division by zero" 6501 'DB 1 / 0'

echo "$pass ok, $fail failed"
[ "$fail" -eq 0 ]
