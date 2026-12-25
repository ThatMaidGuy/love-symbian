#!/bin/bash
# Cross-build LÖVE 11.4 for Symbian^3 (Nokia C6-01).
#
# Usage: ./build-symbian-linux.sh
#
# Environment overrides:
#   EPOCROOT  Symbian^3 SDK root (contains epoc32/)
#   TC        bin directory with arm-none-symbianelf-gcc / g++
#   GNU_TOOLS directory with elf2e32, rcomp, mifconv, makesis, signsis
#   KEYS      directory containing testcert.cer and testkey.key
#   CERT/KEY  explicit signing certificate / key paths
#   OUT       output directory for love-symbian.sisx (default: build/output)
#   JOBS      parallel make jobs (default: 4)
#   SYMBIAN_DISTROBOX  distrobox container used for makesis/signsis
#                      when libcrypto.so.1.1 is not available on the host
set -e

ROOT="$(cd "$(dirname "$0")" && pwd)"

EPOCROOT="${EPOCROOT:-$HOME/symbian-godot/symbian-sdks/symbian3}"
TC="${TC:-$HOME/symbian-godot/gcc-builds/gcc-12.1.0/bin}"
GNU_TOOLS="${GNU_TOOLS:-$HOME/symbian-godot/arm-gcce-4.6.3/bin}"
KEYS="${KEYS:-$HOME/symbian-godot/symbian-keys}"
CERT="${CERT:-$KEYS/testcert.cer}"
KEY="${KEY:-$KEYS/testkey.key}"
OUT="${OUT:-$ROOT/build/output}"
DISTROBOX="${SYMBIAN_DISTROBOX:-SymbianSDK}"
BIN="$ROOT/build/bin"
TOOLS="$ROOT/build/tools"

# makesis/signsis from GnuPoc need libcrypto.so.1.1.  If it is not present on
# the host, transparently re-run inside the SymbianSDK distrobox when available.
if [ -z "$LOVE_SYMBIAN_IN_DISTROBOX" ] && [ ! -e /usr/lib/x86_64-linux-gnu/libcrypto.so.1.1 ] && command -v distrobox >/dev/null 2>&1; then
    exec distrobox enter "$DISTROBOX" -- env \
        LOVE_SYMBIAN_IN_DISTROBOX=1 \
        EPOCROOT="$EPOCROOT" TC="$TC" GNU_TOOLS="$GNU_TOOLS" \
        KEYS="$KEYS" CERT="$CERT" KEY="$KEY" OUT="$OUT" JOBS="${JOBS:-4}" \
        bash -lc "cd '$ROOT' && LOVE_SYMBIAN_IN_DISTROBOX=1 ./build-symbian-linux.sh"
fi

missing=0
for f in \
    "$TC/arm-none-symbianelf-g++" "$TC/arm-none-symbianelf-gcc" \
    "$GNU_TOOLS/elf2e32" "$GNU_TOOLS/rcomp" "$GNU_TOOLS/mifconv" \
    "$GNU_TOOLS/makesis" "$GNU_TOOLS/signsis" \
    "$EPOCROOT/epoc32/include/e32base.h"; do
    if [ ! -e "$f" ]; then
        echo "error: required build tool/file not found: $f" >&2
        missing=1
    fi
done
if [ "$missing" != 0 ]; then
    echo "Set EPOCROOT / TC / GNU_TOOLS (see SYMBIAN.md)." >&2
    exit 1
fi

if [ ! -f "$CERT" ] || [ ! -f "$KEY" ]; then
    echo "error: signing certificate or key not found: $CERT / $KEY" >&2
    echo "       set CERT and KEY (or KEYS) to your self-signed Symbian cert/key." >&2
    exit 1
fi

export EPOCROOT TC
export PATH="$GNU_TOOLS:$PATH"

make -C "$ROOT" -f Makefile.symbian -j"${JOBS:-4}" all

mkdir -p "$BIN" "$TOOLS" "$OUT"

# ELF -> Symbian E32E executable
"$GNU_TOOLS/elf2e32" \
    --capability="LocalServices+ReadUserData+UserEnvironment+WriteUserData+NetworkServices" \
    --elfinput="$BIN/love.exe.sym" \
    --output="$BIN/love.exe" \
    --libpath="$EPOCROOT/epoc32/release/armv5/lib" \
    --linkas="love.exe" \
    --fpu=softvfp \
    --uid1=0x1000007a \
    --uid2=0x100039ce \
    --uid3=0xA0060D08 \
    --sid=0xA0060D08 \
    --vid=0x00000000 \
    --targettype=EXE \
    --dlldata \
    --ignorenoncallable \
    --heap=0x800000,0xd000000 \
    --stack=0x40000 \
    --smpsafe

echo "==> love.exe built: $(ls -lh "$BIN/love.exe" | awk '{print $5}')"

# Resource compilation: main app resource
"$TC/arm-none-symbianelf-g++" \
    -D_POSIX_C_SOURCE=200112 -D__ARM_ARCH_5__ -DNDEBUG -D_UNICODE -D__SYMBIAN32__ \
    -D__SERIES60_31__ -D__GCCE__ -D__EPOC32__ -D__MARM__ -D__EABI__ -D__MARM_ARMV5__ \
    -D__MARM_THUMB__ -D__MARM_INTERWORK__ -D__EXE__ -D__SUPPORT_CPP_EXCEPTIONS__ \
    -D__PRODUCT_INCLUDE__="\"$EPOCROOT/epoc32/include/variant/symbian_os.hrh\"" \
    -isystem "$ROOT/platform/symbian/shims" \
    -isystem "$EPOCROOT/epoc32/include/platform/mw" \
    -isystem "$EPOCROOT/epoc32/include/platform" \
    -isystem "$EPOCROOT/epoc32/include/mw" \
    -isystem "$EPOCROOT/epoc32/include/stdapis" \
    -isystem "$EPOCROOT/epoc32/include/stdapis/stlportv5" \
    -isystem "$EPOCROOT/epoc32/include" \
    -I"$ROOT/platform/symbian/sis" -I"$BIN" \
    -x c++ -E -P -o "$TOOLS/love.pprss" "$ROOT/platform/symbian/sis/love.rss"

"$GNU_TOOLS/rcomp" -s"$TOOLS/love.pprss" -h"$BIN/love.rsg" -o"$BIN/love.rsc" -u

# Resource compilation: app registration resource (needs generated love.rsg)
"$TC/arm-none-symbianelf-g++" \
    -D_POSIX_C_SOURCE=200112 -D__ARM_ARCH_5__ -DNDEBUG -D_UNICODE -D__SYMBIAN32__ \
    -D__SERIES60_31__ -D__GCCE__ -D__EPOC32__ -D__MARM__ -D__EABI__ -D__MARM_ARMV5__ \
    -D__MARM_THUMB__ -D__MARM_INTERWORK__ -D__EXE__ -D__SUPPORT_CPP_EXCEPTIONS__ \
    -D__PRODUCT_INCLUDE__="\"$EPOCROOT/epoc32/include/variant/symbian_os.hrh\"" \
    -isystem "$ROOT/platform/symbian/shims" \
    -isystem "$EPOCROOT/epoc32/include/platform/mw" \
    -isystem "$EPOCROOT/epoc32/include/platform" \
    -isystem "$EPOCROOT/epoc32/include/mw" \
    -isystem "$EPOCROOT/epoc32/include/stdapis" \
    -isystem "$EPOCROOT/epoc32/include/stdapis/stlportv5" \
    -isystem "$EPOCROOT/epoc32/include" \
    -I"$ROOT/platform/symbian/sis" -I"$BIN" \
    -x c++ -E -P -o "$TOOLS/love_reg.pprss" "$ROOT/platform/symbian/sis/love_reg.rss"

"$GNU_TOOLS/rcomp" -s"$TOOLS/love_reg.pprss" -h"$BIN/love_reg.rsg" -o"$BIN/love_reg.rsc" -u

# Icon
"$GNU_TOOLS/mifconv" "$BIN/love_icon.mif" -c32 "$ROOT/platform/symbian/sis/love_icon.svg"

# Package
cp -f "$ROOT/platform/symbian/sis/love.pkg" "$TOOLS/love.pkg"
(cd "$ROOT" && "$GNU_TOOLS/makesis" build/tools/love.pkg build/bin/love.sis)
"$GNU_TOOLS/signsis" -s "$BIN/love.sis" "$BIN/love-symbian.sisx" "$CERT" "$KEY"

cp -f "$BIN/love-symbian.sisx" "$OUT/love-symbian.sisx"
cp -f "$BIN/love.sis" "$OUT/love-symbian.sis" 2>/dev/null || true

echo "==> $OUT/love-symbian.sisx ($(ls -lh "$OUT/love-symbian.sisx" | awk '{print $5}'))"
