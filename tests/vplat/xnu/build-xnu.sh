#!/bin/bash
# build-xnu.sh WORKDIR - build the open-source Darwin kernel (XNU, Apple
# Public Source License 2.0) for x86-64 on a Mac with Xcode, from Apple's
# published sources (github.com/apple-oss-distributions), for the mvplat
# XNU boot probe (docs/VPLAT.md). Nothing it fetches or builds belongs in
# this repository: run it on a scratch machine (the GitHub macOS runner of
# .github/workflows/xnu-probe.yml) and keep the results there.
#
# The tags match a macOS 15 SDK; set XNU_TAG, DTRACE_TAG, AV_TAG,
# DISPATCH_TAG (and RC_DARWIN_KERNEL_VERSION) to build another release.
set -euo pipefail
W=${1:?usage: build-xnu.sh WORKDIR}
HERE=$(cd "$(dirname "$0")" && pwd)
XNU_TAG=${XNU_TAG:-xnu-11417.140.69}
DTRACE_TAG=${DTRACE_TAG:-dtrace-411}
AV_TAG=${AV_TAG:-AvailabilityVersions-151}
DISPATCH_TAG=${DISPATCH_TAG:-libdispatch-1521.140.2}
# the Darwin version of that XNU (macOS 15.6 = Darwin 24.6.0); the build
# reads it from a Kernel Debug Kit otherwise
export RC_DARWIN_KERNEL_VERSION=${RC_DARWIN_KERNEL_VERSION:-24.6.0}
mkdir -p "$W"
cd "$W"
SDK=$(xcrun --sdk macosx --show-sdk-path)
TC=$(xcode-select -p)/Toolchains/XcodeDefault.xctoolchain
NCPU=$(sysctl -n hw.ncpu)
echo "SDK $SDK ($(xcrun --sdk macosx --show-sdk-version)), Xcode $(xcodebuild -version | head -1), $NCPU CPUs"
get() { [ -d "$2" ] || git clone -q --depth 1 --branch "$1" "https://github.com/apple-oss-distributions/$2.git" "$2"; }
get "$XNU_TAG" xnu
get "$DTRACE_TAG" dtrace
get "$AV_TAG" AvailabilityVersions
get "$DISPATCH_TAG" libdispatch

echo "== dtrace's CTF tools"
(cd dtrace && xcodebuild install -quiet -sdk macosx CODE_SIGN_IDENTITY=- CODE_SIGNING_REQUIRED=NO -target ctfconvert -target ctfdump -target ctfmerge \
   ARCHS=arm64 SRCROOT="$PWD" OBJROOT="$W/b/dtrace/obj" SYMROOT="$W/b/dtrace/sym" DSTROOT="$W/b/dtrace/dst" > "$W/dtrace.log" 2>&1) ||
  { grep -n "error" "$W/dtrace.log" | head -20; exit 1; }
for t in ctfconvert ctfdump ctfmerge; do
  f=$(find "$W/b/dtrace/dst" -name $t -type f -perm -u+x | head -1)
  [ -n "$f" ] || { echo "no $t built"; find "$W/b/dtrace/dst" | head -20; exit 1; }
  sudo install -m 755 "$f" "$TC/usr/bin/$t"
done

echo "== AvailabilityVersions"
(cd AvailabilityVersions && make install -j"$NCPU" OBJROOT="$W/b/av/obj" SYMROOT="$W/b/av/sym" DSTROOT="$W/b/av/dst")
sudo ditto "$W/b/av/dst/usr/local" "$SDK/usr/local"

echo "== XNU headers"
(cd xnu && make SDKROOT=macosx ARCH_CONFIGS=X86_64 KERNEL_CONFIGS=DEVELOPMENT installhdrs \
   OBJROOT="$W/b/hdrs/obj" SYMROOT="$W/b/hdrs/sym" DSTROOT="$W/b/hdrs/dst" > "$W/hdrs.log" 2>&1) || { tail -40 "$W/hdrs.log"; exit 1; }
# only the kernel's own headers (Kernel.framework, usr/local): its
# usr/include copies would replace the SDK's user headers
for d in System/Library/Frameworks/Kernel.framework usr/local; do
  [ -d "$W/b/hdrs/dst/$d" ] && sudo ditto "$W/b/hdrs/dst/$d" "$SDK/$d"
done

echo "== libfirehose_kernel"
(cd libdispatch && xcodebuild install -quiet -sdk macosx CODE_SIGN_IDENTITY=- CODE_SIGNING_REQUIRED=NO ARCHS=x86_64 VALID_ARCHS=x86_64 -target libfirehose_kernel \
   PRODUCT_NAME=firehose_kernel SRCROOT="$PWD" OBJROOT="$W/b/fh/obj" SYMROOT="$W/b/fh/sym" DSTROOT="$W/b/fh/dst")
sudo ditto "$W/b/fh/dst/usr/local" "$SDK/usr/local"

# headers XNU includes that Apple does not publish: stand-ins, where the
# kernel build looks (usr/local/include/kernel)
for h in TrustCache/API.h CodeSignature/Entitlements.h; do
  sudo mkdir -p "$SDK/usr/local/include/kernel/$(dirname $h)"
  sudo cp "$HERE/stub/$h" "$SDK/usr/local/include/kernel/$h"
done

python3 "$HERE/patch-xnu.py" "$W/xnu"

echo "== XNU (X86_64 DEVELOPMENT)"
rc=0
(cd xnu && make -k -j"$NCPU" SDKROOT=macosx ARCH_CONFIGS=X86_64 KERNEL_CONFIGS=DEVELOPMENT BUILD_WERROR=0 \
   OBJROOT="$W/b/xnu/obj" SYMROOT="$W/b/xnu/sym" DSTROOT="$W/b/xnu/dst" > "$W/xnu.log" 2>&1) || rc=$?
if [ $rc != 0 ]; then
  set +e +o pipefail
  echo "-- make exit $rc; failed targets and distinct errors:"
  grep -h "\*\*\* \[" "$W/xnu.log" | sort -u | head -30
  grep -h "error:" "$W/xnu.log" | sed "s|^.*/xnu/||" | sort | uniq -c | sort -rn | head -60
  grep -h -A3 "Undefined symbols" "$W/xnu.log" | sort -u | head -60
  set -e -o pipefail
fi
K=$(find "$W/b/xnu/obj" -name kernel.development -type f | head -1)
[ -n "$K" ] || { echo "no kernel.development"; exit 1; }
echo "kernel: $K"
ls -l "$K"
