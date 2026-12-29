#!/bin/sh
# Build or install the ps5-payload-sdk used by this project.
#
# The released SDK zip (v0.50) + the crt object from commit dfcd88c are the
# exact combination used by current 14.42-supporting payloads. We install the
# SDK into ${SDK_DIR:-$HOME/ps5-payload-sdk} and overlay the newer crt.
#
# Requirements (Debian/Ubuntu): clang-18 lld-18 llvm-18 llvm-18-dev make wget unzip
set -eu

SDK_VERSION="${SDK_VERSION:-v0.50}"
SDK_SHA256="${SDK_SHA256:-2993a69e52fea04a32bf1753318fc60b3f918ab635bdf946870e7d1849557bb2}"
CRT_REV="${CRT_REV:-dfcd88c5b30c6afd60a8ee771e46fef23e6a6aa0}"
CRT_SHA256="${CRT_SHA256:-f7c0c8f221c4634355576b4e12d83bda072df0f0614e77147828bc43c6cb1955}"
SDK_DIR="${SDK_DIR:-$HOME/ps5-payload-sdk}"
LLVM_CONFIG_BIN="${LLVM_CONFIG:-/usr/bin/llvm-config-18}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

if [ ! -x "$LLVM_CONFIG_BIN" ] && command -v llvm-config-18 >/dev/null 2>&1; then
    LLVM_CONFIG_BIN="$(command -v llvm-config-18)"
fi

echo "[sdk] downloading ps5-payload-sdk ${SDK_VERSION}"
wget -q -O "$WORK/sdk.zip" \
    "https://github.com/ps5-payload-dev/sdk/releases/download/${SDK_VERSION}/ps5-payload-sdk.zip"
echo "${SDK_SHA256}  $WORK/sdk.zip" | sha256sum -c -
rm -rf "$SDK_DIR"
mkdir -p "$WORK/unzip" "$SDK_DIR"
unzip -q -d "$WORK/unzip" "$WORK/sdk.zip"
mv "$WORK/unzip/ps5-payload-sdk/." "$SDK_DIR/"

echo "[sdk] overlaying crt from ${CRT_REV}"
wget -q -O "$WORK/crt.tar.gz" \
    "https://github.com/ps5-payload-dev/sdk/archive/${CRT_REV}.tar.gz"
echo "${CRT_SHA256}  $WORK/crt.tar.gz" | sha256sum -c -
tar -xzf "$WORK/crt.tar.gz" -C "$WORK" \
    "sdk-${CRT_REV}/Makefile.inc" "sdk-${CRT_REV}/crt"
make -C "$WORK/sdk-${CRT_REV}/crt" install DESTDIR="$SDK_DIR" \
    LLVM_CONFIG="$LLVM_CONFIG_BIN"

echo "[sdk] installed to $SDK_DIR"
echo "export PS5_PAYLOAD_SDK=$SDK_DIR"
