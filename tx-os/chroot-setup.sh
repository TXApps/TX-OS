#!/bin/bash
set -e
export DEBIAN_FRONTEND=noninteractive LC_ALL=C
apt-get update

# Low-RAM initramfs optimization (reduces boot RAM usage for 256MB systems)
mkdir -p /etc/initramfs-tools/conf.d
printf 'BUSYBOX=y\nCOMPRESS=xz\n' > /etc/initramfs-tools/conf.d/lowram.conf

apt-get install -y --no-install-recommends \
  linux-image-amd64 live-boot live-config live-config-sysvinit sysvinit-core \
  udev util-linux sudo bash kmod procps iproute2 \
  xserver-xorg-core xserver-xorg-input-libinput xserver-xorg-video-fbdev xserver-xorg-video-vesa \
  xinit x11-xserver-utils x11-apps libx11-6 libcairo2 libxcursor1 \
  lxterminal geany network-manager bluez rfkill dbus fonts-roboto fonts-dejavu-core zram-tools \
  x11-xkb-utils xkb-data tzdata wget locales grub2-common grub-pc-bin grub-efi-amd64-bin rsync parted dosfstools e2fsprogs $(cat /tmp/extra)

# --- Build txdesk (the TX desktop), then remove the build tools ---
apt-get install -y --no-install-recommends build-essential pkg-config libx11-dev libcairo2-dev libxcursor-dev
make -C /usr/src/txdesk install
rm -rf /usr/src/txdesk
apt-mark manual libx11-6 libcairo2 libxcursor1 >/dev/null
apt-get purge -y build-essential pkg-config libx11-dev libcairo2-dev libxcursor-dev
apt-get autoremove -y --purge

# Bluetooth service: txos.bluetooth.service (replaces the stock bluez init script)
chmod +x /etc/init.d/txos.bluetooth.service
chown -R root:root /etc/sudoers.d /etc/init.d /usr/share/tx-os /usr/local/sbin /usr/local/bin
chmod +x /usr/local/sbin/txos-install /usr/local/sbin/txos-region /usr/local/bin/txos-detect-tz
chmod 0440 /etc/sudoers.d/*
update-rc.d -f bluetooth remove >/dev/null 2>&1 || true
update-rc.d txos.bluetooth.service defaults

# Cursor theme
mkdir -p /usr/share/icons/TX/cursors && cd /usr/share/tx-os/cursor
echo "24 0 0 cursor.png" > cur.cfg
xcursorgen cur.cfg /usr/share/icons/TX/cursors/left_ptr
for n in default arrow top_left_arrow; do ln -sf left_ptr /usr/share/icons/TX/cursors/$n; done
printf '[Icon Theme]\nName=TX\n' > /usr/share/icons/TX/index.theme
mkdir -p /usr/share/icons/default
printf '[Icon Theme]\nInherits=TX\n' > /usr/share/icons/default/index.theme

# Autologin on tty1 (the tx user is created below at build time)
sed -i 's#^1:2345:respawn.*#1:2345:respawn:/sbin/agetty --autologin tx --noclear tty1 38400 linux#' /etc/inittab
echo "root:toor" | chpasswd
echo "127.0.1.1 TX" >> /etc/hosts
mkdir -p /etc/skel/.local/share/Trash/files

# zram & swap tuning (for low-RAM machines)
echo -e "ALGO=zstd\nPERCENT=50" > /etc/default/zramswap 2>/dev/null || true
mkdir -p /etc/sysctl.d
echo "vm.swappiness=80" > /etc/sysctl.d/99-txos-lowram.conf

# User 'tx': created at build time, not by live-config (autologin needs it)
useradd -m -k /etc/skel -s /bin/bash tx 2>/dev/null || true
for g in sudo audio video netdev plugdev; do getent group $g >/dev/null && usermod -aG $g tx; done
echo "tx:txos" | chpasswd
chown -R tx:tx /home/tx
# sudo password = the tx user's password (txos). Commands the GUI runs without a terminal need NOPASSWD.
printf '%s\n' 'tx ALL=(ALL) ALL' \
  'tx ALL=(root) NOPASSWD: /usr/sbin/poweroff, /sbin/poweroff, /usr/sbin/reboot, /sbin/reboot, /usr/bin/apt-get, /usr/local/sbin/txos-install, /usr/local/sbin/txos-region' \
  > /etc/sudoers.d/txos
chmod 440 /etc/sudoers.d/txos

# English-only system language
sed -i 's/^# *en_US.UTF-8 UTF-8/en_US.UTF-8 UTF-8/' /etc/locale.gen
locale-gen
printf 'LANG=en_US.UTF-8\nLANGUAGE=en_US:en\n' > /etc/default/locale
printf 'XKBMODEL="pc105"\nXKBLAYOUT="us"\nXKBVARIANT=""\nXKBOPTIONS=""\n' > /etc/default/keyboard
ln -sf /usr/share/zoneinfo/UTC /etc/localtime 2>/dev/null || true

# Ensure no pending dpkg configurations
dpkg --configure -a || true

# Shrink the image
apt-get clean; rm -rf /var/lib/apt/lists/* /usr/share/doc/* /usr/share/man/* /usr/share/info/*
find /usr/share/locale -mindepth 1 -maxdepth 1 ! -name 'en*' -exec rm -rf {} +

