#!/bin/bash
# TX OS Raspberry Pi image builder (Devuan arm64). Produces out/TX-OS-pi-arm64.img.xz
# Run as root on an x86-64 Linux machine (needs qemu-user-static) or directly on an arm64 machine.
#   sudo apt-get install debootstrap qemu-user-static binfmt-support parted dosfstools e2fsprogs xz-utils devuan-keyring
#   cd tx-os-pi && sudo ./build.sh
set -euo pipefail
cd "$(dirname "$0")"
SUITE=${SUITE:-daedalus}
MIRROR=${MIRROR:-http://deb.devuan.org/merged}
IMG_SIZE=${IMG_SIZE:-4G}
WITH_FIREFOX=${WITH_FIREFOX:-0}
W=$PWD/work-pi; OUT=$PWD/out; MNT=$W/mnt
IMG=$OUT/TX-OS-pi-arm64.img
LOOP=""

cleanup() {
    umount -lR "$MNT" 2>/dev/null || true
    [ -n "$LOOP" ] && losetup -d "$LOOP" 2>/dev/null || true
}
trap cleanup EXIT
umount -lR "$MNT" 2>/dev/null || true
rm -rf "$W"; mkdir -p "$MNT" "$OUT"

HOST_ARCH=$(uname -m); NEED_QEMU=0
if [ "$HOST_ARCH" != "aarch64" ]; then
    NEED_QEMU=1
    [ -x /usr/bin/qemu-aarch64-static ] || { echo "qemu-user-static is required to build an arm64 image on $HOST_ARCH"; exit 1; }
fi

echo "== 1/6 Creating the empty image ($IMG_SIZE)"
rm -f "$IMG"; truncate -s "$IMG_SIZE" "$IMG"
parted -s "$IMG" mklabel msdos mkpart primary fat32 4MiB 260MiB mkpart primary ext4 260MiB 100% set 1 lba on
LOOP=$(losetup -fP --show "$IMG")
for i in 1 2 3 4 5 6 7 8 9 10; do [ -b "${LOOP}p2" ] && break; partprobe "$LOOP" 2>/dev/null || true; sleep 1; done
[ -b "${LOOP}p2" ] || { echo "loop partitions did not appear"; exit 1; }
mkfs.vfat -F 32 -n TXBOOT "${LOOP}p1" >/dev/null
mkfs.ext4 -F -q -L txos-root "${LOOP}p2"
mount "${LOOP}p2" "$MNT"; mkdir -p "$MNT/boot/firmware"; mount "${LOOP}p1" "$MNT/boot/firmware"

echo "== 2/6 Bootstrapping Devuan $SUITE (arm64)"
[ -e /usr/share/debootstrap/scripts/$SUITE ] || ln -s sid /usr/share/debootstrap/scripts/$SUITE
KR=/usr/share/keyrings/devuan-archive-keyring.gpg
if [ -f $KR ]; then KO="--keyring=$KR"; else KO="--no-check-gpg"; fi
debootstrap --foreign --arch=arm64 --variant=minbase $KO --include=devuan-keyring,ca-certificates $SUITE "$MNT" "$MIRROR"
[ $NEED_QEMU = 1 ] && cp /usr/bin/qemu-aarch64-static "$MNT/usr/bin/"
chroot "$MNT" /debootstrap/debootstrap --second-stage

echo "== 3/6 Copying TX OS files"
tar -C overlay -cf - . | tar -C "$MNT" -xf - --no-same-owner       # overlay files, owned by root
mkdir -p "$MNT/usr/share/tx-os/cursor" "$MNT/usr/src"
cp assets/TX.png "$MNT/usr/share/tx-os/TX.png"
cp assets/cursor.png "$MNT/usr/share/tx-os/cursor/cursor.png"
rm -rf txdesk/txdesk txdesk/txsetup txdesk/txstore txdesk/txapplet txdesk/txfiles
cp -a txdesk "$MNT/usr/src/txdesk"
sed -i "s/@SUITE@/$SUITE/g;s#@MIRROR@#$MIRROR#g;s/ main\$/ main non-free-firmware/" "$MNT/etc/apt/sources.list"
echo "TX" > "$MNT/etc/hostname"
EXTRA=""; [ "$WITH_FIREFOX" = 1 ] && EXTRA="firefox-esr"
echo "$EXTRA" > "$MNT/tmp/extra"
cp chroot-setup.sh "$MNT/tmp/setup.sh"
cp /etc/resolv.conf "$MNT/etc/resolv.conf"

echo "== 4/6 Installing packages (this is slow under qemu)"
mount -t proc proc "$MNT/proc"; mount -t sysfs sys "$MNT/sys"; mount --bind /dev "$MNT/dev"; mount -t devpts devpts "$MNT/dev/pts" || true
chroot "$MNT" /bin/bash /tmp/setup.sh

echo "== 5/6 Cleaning up"
[ $NEED_QEMU = 1 ] && rm -f "$MNT/usr/bin/qemu-aarch64-static"
rm -rf "$MNT"/tmp/* "$MNT"/var/cache/apt/archives/*.deb
: > "$MNT/etc/resolv.conf"
umount -lR "$MNT/dev" "$MNT/proc" "$MNT/sys" 2>/dev/null || true
ls "$MNT/boot/firmware" | head -30
fstrim "$MNT" 2>/dev/null || true; fstrim "$MNT/boot/firmware" 2>/dev/null || true
sync; umount -R "$MNT"; e2fsck -fy "${LOOP}p2" >/dev/null 2>&1 || true
losetup -d "$LOOP"; LOOP=""; trap - EXIT

echo "== 6/6 Compressing"
xz -T0 -6 -f "$IMG"
ls -lh "$IMG.xz"
