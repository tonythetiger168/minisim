#!/bin/sh
# get-linux-x86.sh - fetch a stock x86-64 Linux kernel for the x86-64 Linux
# boot test: Ubuntu 24.04's generic kernel (a bzImage) and its static
# BusyBox, from the Ubuntu archive. They are test inputs, run inside mvplat;
# nothing of them is shipped.
#   tests/vplat/get-linux-x86.sh DIR      -> DIR/bzImage-x86, DIR/busybox-x86
#   tests/vplat/get-linux-x86.sh DIR mods -> also DIR/mods-x86/*.ko: the kernel's
#        AHCI, NVMe and Intel 82574L (e1000e) drivers (modules in this kernel; needs zstd)
# Then: MVPLAT_X86_KERNEL=DIR/bzImage-x86 MVPLAT_X86_BUSYBOX=DIR/busybox-x86
#       [MVPLAT_X86_MODULES=DIR/mods-x86] ctest -R mvplat
set -e
dir=${1:?usage: get-linux-x86.sh DIR}
mkdir -p "$dir"
cd "$dir"
deb=linux-image-6.8.0-71-generic_6.8.0-71.71_amd64.deb
[ -f "$deb" ] || curl -fsSL -o "$deb" "http://archive.ubuntu.com/ubuntu/pool/main/l/linux-signed/$deb"
rm -rf x
dpkg-deb -x "$deb" x
cp x/boot/vmlinuz-* bzImage-x86
rm -rf x
bb=busybox-static_1.36.1-6ubuntu3.1_amd64.deb
[ -f "$bb" ] || curl -fsSL -o "$bb" "http://archive.ubuntu.com/ubuntu/pool/main/b/busybox/$bb"
dpkg-deb -x "$bb" x
cp x/usr/bin/busybox busybox-x86
rm -rf x
if [ "${2:-}" = mods ]; then
  md=linux-modules-6.8.0-71-generic_6.8.0-71.71_amd64.deb
  [ -f "$md" ] || curl -fsSL -o "$md" "http://archive.ubuntu.com/ubuntu/pool/main/l/linux/$md"
  dpkg-deb -x "$md" x
  mkdir -p mods-x86
  for m in nvme-auth nvme-core nvme libahci ahci e1000e; do
    f=$(find x -name "$m.ko.zst" | head -1)
    zstd -q -d -f "$f" -o "mods-x86/$m.ko"
  done
  rm -rf x
fi
echo "$dir/bzImage-x86 $dir/busybox-x86"
