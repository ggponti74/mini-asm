#!/bin/sh
set -eu

ASM=${1:-./mini-asm}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
pass=0
fail=0

check_bytes() {
    name=$1
    source=$2
    expected=$3
    printf '%s\n' "$source" > "$TMP/source.asm"
    if "$ASM" -t z80 -o "$TMP/out.bin" "$TMP/source.asm" >"$TMP/log" 2>&1 &&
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
    source=$2
    printf '%s\n' "$source" > "$TMP/source.asm"
    if "$ASM" -t z80 -o "$TMP/out.bin" "$TMP/source.asm" >"$TMP/log" 2>&1; then
        echo "FAIL   $name (unexpectedly assembled)"
        fail=$((fail + 1))
    else
        pass=$((pass + 1))
    fi
}

check_bytes "Z80 DB/DEFB bytes and quoted strings" \
    'DB $3E,66,"Hi",0
DEFB 255,-1' \
    "3e42486900ffff"

check_bytes "Z80 DW/DEFW little-endian words" \
    'DW $1234,0,65535
DEFW -1' \
    "34120000ffffffff"

check_bytes "Z80 ORG, DS/DEFS, labels and forward references" \
    'COUNT EQU 2
FILL EQU $AA
ORG $0000
start: DB $3E,$42
DW $1234
DS COUNT,FILL
DEFS 2
ORG $000C
target: NOP
JP target
JP start' \
    "3e423412aaaa00000000000000c30c00c30000"

# ORG is an absolute location counter. A nonzero --base and an ORG at the
# same address must not introduce padding.
printf 'ORG $0100\nstart: NOP\nJP start\n' > "$TMP/source.asm"
if "$ASM" -t z80 --base 256 -o "$TMP/out.bin" "$TMP/source.asm" >/dev/null 2>&1 &&
   [ "$(od -An -v -tx1 "$TMP/out.bin" | tr -d '[:space:]')" = "00c30001" ]; then
    pass=$((pass + 1))
else
    echo "FAIL   Z80 ORG agrees with --base"
    fail=$((fail + 1))
fi

expect_failure "Z80 ORG rejects backward movement" 'DB 1
ORG 0'
expect_failure "Z80 ORG rejects addresses above 16 bits" 'ORG $10000'
expect_failure "Z80 ORG requires exactly one address" 'ORG 1,2'
expect_failure "Z80 DS rejects negative sizes" 'DS -1'
expect_failure "Z80 DS rejects fill values above one byte" 'DS 1,256'
expect_failure "Z80 DS rejects malformed argument lists" 'DS 1,2,3'
expect_failure "Z80 DS rejects reservations past the address space" 'ORG $FFFF
DS 2'

check_bytes "Z80 ORG and DS accept previously defined labels" \
    'ORG $0100
start: NOP
ORG start + 3
DS start - $FE, $AA
target: NOP' \
    "000000aaaa00"

echo "$pass ok, $fail failed"
[ "$fail" -eq 0 ]
