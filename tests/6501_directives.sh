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
    if "$ASM" -t 6501 -o "$TMP/out.bin" "$TMP/source.asm" >"$TMP/log" 2>&1 &&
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
    if "$ASM" -t 6501 -o "$TMP/out.bin" "$TMP/source.asm" >"$TMP/log" 2>&1; then
        echo "FAIL   $name (unexpectedly assembled)"
        fail=$((fail + 1))
    else
        pass=$((pass + 1))
    fi
}

check_bytes "6501 DB/BYTE values and labels" \
    'VALUE EQU $42
start: DB $A9,VALUE
BYTE -1,0
DW $1234
WORD start' \
    "a942ff0034120000"

check_bytes "6501 ORG, DS/RES fill and forward label" \
    'ORG $0000
start: DB $EA
DS 2,$AA
RES 1
target: DW target
JMP target' \
    "eaaaaa0004004c0400"

printf 'ORG $0100\nstart: NOP\nJMP start\n' > "$TMP/source.asm"
if "$ASM" -t 6501 --base 256 -o "$TMP/out.bin" "$TMP/source.asm" >"$TMP/log" 2>&1 &&
   [ "$(od -An -v -tx1 "$TMP/out.bin" | tr -d '[:space:]')" = "ea4c0001" ]; then
    pass=$((pass + 1))
else
    echo "FAIL   6501 ORG agrees with --base"
    sed 's/^/         /' "$TMP/log"
    fail=$((fail + 1))
fi

expect_failure "6501 ORG rejects backward movement" 'DB 1
ORG 0'
expect_failure "6501 ORG rejects addresses above 16 bits" 'ORG $10000'
expect_failure "6501 ORG requires exactly one address" 'ORG 1,2'
expect_failure "6501 RES rejects negative sizes" 'RES -1'
expect_failure "6501 DS rejects fill values above one byte" 'DS 1,256'
expect_failure "6501 RES rejects malformed argument lists" 'RES 1,2,3'
expect_failure "6501 reservation rejects address-space overflow" 'ORG $FFFF
RES 2'
expect_failure "6501 DB rejects out-of-range values" 'DB 256'
expect_failure "6501 WORD rejects out-of-range values" 'WORD 65536'

# The shared dc.w directive remains big-endian, while the 6501-specific
# DW/WORD directives use the CPU's little-endian byte order.
printf 'dc.w target\ntarget: NOP\n' > "$TMP/source.asm"
if "$ASM" -t 6501 --base 65535 -o "$TMP/out.bin" "$TMP/source.asm" >"$TMP/log" 2>&1 &&
   [ "$(od -An -v -tx1 "$TMP/out.bin" | tr -d '[:space:]')" = "0001ea" ]; then
    pass=$((pass + 1))
else
    echo "FAIL   6501 dc.w label across address wrap remains big-endian"
    sed 's/^/         /' "$TMP/log"
    fail=$((fail + 1))
fi

printf 'DW target\ntarget: NOP\n' > "$TMP/source.asm"
if "$ASM" -t 6501 --base 65535 -o "$TMP/out.bin" "$TMP/source.asm" >"$TMP/log" 2>&1 &&
   [ "$(od -An -v -tx1 "$TMP/out.bin" | tr -d '[:space:]')" = "0100ea" ]; then
    pass=$((pass + 1))
else
    echo "FAIL   6501 DW label across address wrap is little-endian"
    sed 's/^/         /' "$TMP/log"
    fail=$((fail + 1))
fi

check_bytes "6501 ORG and DS accept previously defined labels" \
    'ORG $0100
start: NOP
ORG start + 3
DS start - $FE, $AA
target: NOP' \
    "000000aaaa00"

echo "$pass ok, $fail failed"
[ "$fail" -eq 0 ]
