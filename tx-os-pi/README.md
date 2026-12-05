# TX OS for Raspberry Pi (tx-os-pi)
SD card image of TX OS (Devuan arm64). It boots straight from the SD card: no live session, no "Run from RAM", no "Install to hard disk".
The setup app starts with keyboard & time zone, then apps & background. Login: `tx` / `txos` (autologin; sudo password `txos`).

Supported: Raspberry Pi 3, 3+, 4, 400, CM4, Zero 2 W (64-bit). Not supported: Pi 1, Zero, Pi 2 (32-bit); Pi 5 will most likely not boot (Debian 12 `raspi-firmware` covers the Pi 0-4 families).

## Build with GitHub (this folder lives in the same repository as `tx-os/`)
1. The repository must be public (the `ubuntu-24.04-arm` runner is free for public repositories only).
2. Actions -> *Build TX OS* -> Run workflow -> `target: pi`. About 30-60 minutes.
3. Download `TX-OS-raspberry-pi` from the run's Artifacts (it contains `TX-OS-pi-arm64.img.xz`).
Private repository: choose `target: pi-qemu` instead (x86 runner + qemu, much slower).

## Build locally (arm64, or x86-64 with qemu-user-static), as root
    sudo apt-get install debootstrap qemu-user-static binfmt-support parted dosfstools e2fsprogs xz-utils devuan-keyring
    cd tx-os-pi && sudo ./build.sh       # IMG_SIZE=8G for a bigger image, WITH_FIREFOX=1 to add Firefox

## Write to the SD card
Raspberry Pi Imager -> Choose OS -> Use custom -> the `.img.xz`, or
    xzcat TX-OS-pi-arm64.img.xz | sudo dd of=/dev/sdX bs=4M status=progress conv=fsync     # check the device name!
The first boot grows the root partition to fill the card (`txos-firstboot` / `txos-resize-root`), so it takes a little longer. Wi-Fi: panel icon. Internet is needed for the TX Store.

## Files
`build.sh` (image builder), `chroot-setup.sh` (runs inside the image), `overlay/` (files copied into the image), `txdesk/` (desktop, setup app, store, file manager and panel pop-ups, built with `make PI=1`), `assets/`.
The other apps, the store catalog and the sound/network/Bluetooth pop-ups are the same as in `tx-os/`. See that README for details.

## Troubleshooting: slow or glitchy graphics
The desktop must be drawn by the GPU. Check it on the Pi:

    grep -i glamor ~/.local/share/xorg/Xorg.0.log      # should say that glamor acceleration is enabled

**Slow, laggy mouse (software rendering):** an old image may contain a wrong `20-txos-pi.conf` that forces CPU rendering (`AccelMethod none`). Remove it and reboot:

    sudo rm -f /etc/X11/xorg.conf.d/20-txos-pi.conf
    sudo reboot

The new image ships a config that turns GPU acceleration on. The desktop and window frames also no longer allocate screen-sized buffers on every redraw (that used up GPU memory on 512 MB boards such as the Pi 3A+).

**Noise or broken pixels still appear:** the GPU memory is probably too small for a 1080p screen. Try, one at a time (edit `/boot/firmware/cmdline.txt`, keep it a single line, add with a space):
1. `video=HDMI-A-1:1280x720@60` (lower resolution = much less memory and load)
2. `cma=128M` (more contiguous memory for the GPU)
Also check the power supply (`dmesg | grep -i volt`) and the HDMI cable. If it still fails, send `dmesg | grep -i -E "vc4|drm|cma|volt"` and `~/.local/share/xorg/Xorg.0.log`.
