#!/bin/bash
# TX OS ISO builder (Devuan based). Run as root.
set -euo pipefail
cd "$(dirname "$0")"
SUITE=${SUITE:-daedalus}
MIRROR=${MIRROR:-http://deb.devuan.org/merged}
WITH_FIREFOX=${WITH_FIREFOX:-0}
W=$PWD/work; OUT=$PWD/out
umount -lR "$W/rootfs/"{proc,sys,dev} 2>/dev/null || true
rm -rf "$W"; mkdir -p "$W/iso/live" "$W/iso/boot/grub" "$OUT"

[ -e /usr/share/debootstrap/scripts/$SUITE ] || ln -s sid /usr/share/debootstrap/scripts/$SUITE
KR=/usr/share/keyrings/devuan-archive-keyring.gpg
if [ -f $KR ]; then KO="--keyring=$KR"; else KO="--no-check-gpg"; fi
debootstrap --variant=minbase --arch=amd64 $KO --include=devuan-keyring,ca-certificates \
  $SUITE "$W/rootfs" $MIRROR

# overlay + assets
cp -a overlay/. "$W/rootfs/"
chown -R root:root "$W/rootfs"
mkdir -p "$W/rootfs/usr/share/tx-os/cursor"
cp assets/TX.png "$W/rootfs/usr/share/tx-os/TX.png"
cp assets/cursor.png "$W/rootfs/usr/share/tx-os/cursor/cursor.png"
mkdir -p "$W/rootfs/usr/src"; rm -rf txdesk/txdesk; cp -a txdesk "$W/rootfs/usr/src/txdesk"
sed -i "s/@SUITE@/$SUITE/g;s#@MIRROR@#$MIRROR#g" "$W/rootfs/etc/apt/sources.list"
echo "TX" > "$W/rootfs/etc/hostname"
EXTRA=""; [ "$WITH_FIREFOX" = 1 ] && EXTRA="firefox-esr"
echo "$EXTRA" > "$W/rootfs/tmp/extra"
cp chroot-setup.sh "$W/rootfs/tmp/setup.sh"

mount -t proc proc "$W/rootfs/proc"; mount -t sysfs sys "$W/rootfs/sys"; mount --bind /dev "$W/rootfs/dev"
trap 'umount -lR "$W/rootfs/"{proc,sys,dev} 2>/dev/null || true' EXIT
chroot "$W/rootfs" /bin/bash /tmp/setup.sh
umount -lR "$W/rootfs/"{proc,sys,dev}; trap - EXIT

cp "$W"/rootfs/boot/vmlinuz-* "$W/iso/live/vmlinuz"
cp "$W"/rootfs/boot/initrd.img-* "$W/iso/live/initrd.img"
rm -rf "$W"/rootfs/boot/{vmlinuz,initrd.img}-* "$W"/rootfs/tmp/*
mksquashfs "$W/rootfs" "$W/iso/live/filesystem.squashfs" -comp xz -b 128K -noappend
cp grub.cfg "$W/iso/boot/grub/grub.cfg"
grub-mkrescue -o "$OUT/TX-OS.iso" "$W/iso" -- -volid TXOS
ls -lh "$OUT/TX-OS.iso"
