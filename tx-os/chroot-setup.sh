#!/bin/bash
set -e
export DEBIAN_FRONTEND=noninteractive LC_ALL=C
apt-get update
apt-get install -y --no-install-recommends \
  linux-image-amd64 live-boot live-config live-config-sysvinit sysvinit-core \
  udev util-linux sudo bash kmod procps iproute2 \
  xserver-xorg-core xserver-xorg-input-libinput xserver-xorg-video-fbdev xserver-xorg-video-vesa \
  xinit x11-xserver-utils x11-apps libx11-6 libcairo2 libxcursor1 \
  lxterminal geany network-manager bluez rfkill dbus fonts-roboto fonts-dejavu-core zram-tools $(cat /tmp/extra)

# --- txdesk (TX masaustu) derle, sonra derleme araclarini sil ---
apt-get install -y --no-install-recommends build-essential pkg-config libx11-dev libcairo2-dev libxcursor-dev
make -C /usr/src/txdesk install
rm -rf /usr/src/txdesk
apt-mark manual libx11-6 libcairo2 libxcursor1 >/dev/null
apt-get purge -y build-essential pkg-config libx11-dev libcairo2-dev libxcursor-dev
apt-get autoremove -y --purge

# Bluetooth servisi: txos.bluetooth.service (stok bluez servisi yerine)
chmod +x /etc/init.d/txos.bluetooth.service
chown -R root:root /etc/sudoers.d /etc/init.d /usr/share/tx-os
chmod 0440 /etc/sudoers.d/*
update-rc.d -f bluetooth remove >/dev/null 2>&1 || true
update-rc.d txos.bluetooth.service defaults

# Imleç teması
mkdir -p /usr/share/icons/TX/cursors && cd /usr/share/tx-os/cursor
echo "24 0 0 cursor.png" > cur.cfg
xcursorgen cur.cfg /usr/share/icons/TX/cursors/left_ptr
for n in default arrow top_left_arrow; do ln -sf left_ptr /usr/share/icons/TX/cursors/$n; done
printf '[Icon Theme]\nName=TX\n' > /usr/share/icons/TX/index.theme
mkdir -p /usr/share/icons/default
printf '[Icon Theme]\nInherits=TX\n' > /usr/share/icons/default/index.theme

# tty1 otomatik giris (tx kullanicisi asagida build aninda olusturulur)
sed -i 's#^1:2345:respawn.*#1:2345:respawn:/sbin/agetty --autologin tx --noclear tty1 38400 linux#' /etc/inittab
echo "root:toor" | chpasswd
mkdir -p /etc/skel/.local/share/Trash/files

# Zram (düşük RAM için)
echo -e "ALGO=zstd\nPERCENT=50" > /etc/default/zramswap 2>/dev/null || true

# Kullanici 'tx': live-config'e guvenmeden build aninda olustur (autologin icin sart)
useradd -m -k /etc/skel -s /bin/bash tx 2>/dev/null || true
for g in sudo audio video netdev plugdev; do getent group $g >/dev/null && usermod -aG $g tx; done
echo "tx:tx" | chpasswd
chown -R tx:tx /home/tx
echo "tx ALL=(ALL) NOPASSWD: ALL" > /etc/sudoers.d/txos
chmod 440 /etc/sudoers.d/txos

# Küçült
apt-get clean; rm -rf /var/lib/apt/lists/* /usr/share/doc/* /usr/share/man/* /usr/share/info/*
find /usr/share/locale -mindepth 1 -maxdepth 1 ! -name 'tr*' ! -name 'en*' -exec rm -rf {} +
