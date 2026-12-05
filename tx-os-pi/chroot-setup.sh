#!/bin/bash
# Runs inside the arm64 chroot of the Raspberry Pi image (started by build.sh).
set -e
export DEBIAN_FRONTEND=noninteractive LC_ALL=C
APT="apt-get -y -o Dpkg::Options::=--force-confold"

# fstab first: the raspi-firmware hooks read it
cat > /etc/fstab <<'EOF'
LABEL=txos-root  /               ext4  defaults,noatime  0  1
LABEL=TXBOOT     /boot/firmware  vfat  defaults          0  2
tmpfs            /tmp            tmpfs defaults,nosuid   0  0
EOF
# raspi-firmware settings, written BEFORE the package is installed
mkdir -p /etc/default
cat > /etc/default/raspi-firmware <<'EOF'
ROOTPART=LABEL=txos-root
CMDLINE="console=tty1 fsck.repair=yes rootwait quiet"
EOF

$APT update
$APT install --no-install-recommends \
  linux-image-arm64 raspi-firmware initramfs-tools firmware-brcm80211 \
  sysvinit-core udev util-linux sudo bash kmod procps iproute2 e2fsprogs parted dosfstools fake-hwclock chrony \
  xserver-xorg-core xserver-xorg-input-libinput xserver-xorg-video-fbdev libgl1-mesa-dri \
  xinit x11-xserver-utils x11-apps libx11-6 libcairo2 libxcursor1 \
  lxterminal geany network-manager wpasupplicant bluez rfkill dbus fonts-roboto fonts-dejavu-core zram-tools zstd alsa-utils \
  x11-xkb-utils xkb-data tzdata wget locales $(cat /tmp/extra)

# Make sure the Raspberry Pi boot files exist (the raspi-firmware hooks normally create them)
update-initramfs -u -k all || true
if [ ! -f /boot/firmware/cmdline.txt ]; then
    echo "raspi-firmware did not write cmdline.txt/config.txt - writing them by hand"
    K=$(ls /boot/vmlinuz-* | sort -V | tail -1); V=${K#/boot/vmlinuz-}
    cp "$K" /boot/firmware/vmlinuz; cp "/boot/initrd.img-$V" /boot/firmware/initrd.img
    cp /usr/lib/linux-image-"$V"/broadcom/*.dtb /boot/firmware/ 2>/dev/null || true
    printf 'arm_64bit=1\nkernel=vmlinuz\ninitramfs initrd.img followkernel\ndtparam=audio=on\ndisable_overscan=1\n' > /boot/firmware/config.txt
    echo "console=tty1 root=LABEL=txos-root rootfstype=ext4 fsck.repair=yes rootwait quiet" > /boot/firmware/cmdline.txt
fi
grep -q "root=LABEL=txos-root" /boot/firmware/cmdline.txt || sed -i 's#root=[^ ]*#root=LABEL=txos-root#' /boot/firmware/cmdline.txt
echo "--- /boot/firmware/cmdline.txt"; cat /boot/firmware/cmdline.txt; echo "--- /boot/firmware/config.txt"; cat /boot/firmware/config.txt
ls /boot/firmware/start*.elf >/dev/null 2>&1 || { echo "ERROR: Raspberry Pi firmware files (start*.elf) are missing from /boot/firmware"; exit 1; }

# --- Build txdesk (the TX desktop) for the Pi, then remove the build tools ---
$APT install --no-install-recommends build-essential pkg-config libx11-dev libcairo2-dev libxcursor-dev
make -C /usr/src/txdesk PI=1 install
rm -rf /usr/src/txdesk
apt-mark manual libx11-6 libcairo2 libxcursor1 >/dev/null
$APT purge build-essential pkg-config libx11-dev libcairo2-dev libxcursor-dev
$APT autoremove --purge

# Services: Bluetooth (txos.bluetooth.service) and the first-boot root resize
chmod +x /etc/init.d/txos.bluetooth.service /etc/init.d/txos-firstboot
chown -R root:root /etc/sudoers.d /etc/init.d /usr/share/tx-os /usr/local/sbin /usr/local/bin
chmod +x /usr/local/sbin/txos-region /usr/local/sbin/txos-store /usr/local/sbin/txos-resize-root /usr/local/bin/txos-detect-tz /usr/local/bin/txstore-selftest
chmod 0440 /etc/sudoers.d/*
update-rc.d -f bluetooth remove >/dev/null 2>&1 || true
update-rc.d txos.bluetooth.service defaults
update-rc.d txos-firstboot defaults

# Cursor theme
mkdir -p /usr/share/icons/TX/cursors && cd /usr/share/tx-os/cursor
echo "24 0 0 cursor.png" > cur.cfg
xcursorgen cur.cfg /usr/share/icons/TX/cursors/left_ptr
for n in default arrow top_left_arrow; do ln -sf left_ptr /usr/share/icons/TX/cursors/$n; done
printf '[Icon Theme]\nName=TX\n' > /usr/share/icons/TX/index.theme
mkdir -p /usr/share/icons/default
printf '[Icon Theme]\nInherits=TX\n' > /usr/share/icons/default/index.theme

# Autologin on tty1 (the tx user is created below)
sed -i 's#^1:2345:respawn.*#1:2345:respawn:/sbin/agetty --autologin tx --noclear tty1 38400 linux#' /etc/inittab
echo "root:toor" | chpasswd
echo "127.0.1.1 TX" >> /etc/hosts
mkdir -p /etc/skel/.local/share/Trash/files

# zram & swap tuning
echo -e "ALGO=zstd\nPERCENT=25" > /etc/default/zramswap 2>/dev/null || true
mkdir -p /etc/sysctl.d
echo "vm.swappiness=80" > /etc/sysctl.d/99-txos-lowram.conf

# User 'tx'
useradd -m -k /etc/skel -s /bin/bash tx 2>/dev/null || true
for g in sudo audio video netdev plugdev; do getent group $g >/dev/null && usermod -aG $g tx; done
echo "tx:txos" | chpasswd
chown -R tx:tx /home/tx
# sudo password = the tx user's password (txos). Commands the GUI runs without a terminal need NOPASSWD.
printf '%s\n' 'tx ALL=(ALL) ALL' \
  'tx ALL=(root) NOPASSWD: /usr/sbin/poweroff, /sbin/poweroff, /usr/sbin/reboot, /sbin/reboot, /usr/bin/apt-get, /usr/local/sbin/txos-region, /usr/local/sbin/txos-store' \
  > /etc/sudoers.d/txos
chmod 440 /etc/sudoers.d/txos

# English-only system language
sed -i 's/^# *en_US.UTF-8 UTF-8/en_US.UTF-8 UTF-8/' /etc/locale.gen
locale-gen
printf 'LANG=en_US.UTF-8\nLANGUAGE=en_US:en\n' > /etc/default/locale
printf 'XKBMODEL="pc105"\nXKBLAYOUT="us"\nXKBVARIANT=""\nXKBOPTIONS=""\n' > /etc/default/keyboard
ln -sf /usr/share/zoneinfo/UTC /etc/localtime 2>/dev/null || true

dpkg --configure -a || true

# Shrink the image
apt-get clean; rm -rf /var/lib/apt/lists/* /usr/share/doc/* /usr/share/man/* /usr/share/info/*
find /usr/share/locale -mindepth 1 -maxdepth 1 ! -name 'en*' -exec rm -rf {} +
