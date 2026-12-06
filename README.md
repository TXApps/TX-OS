# TX OS
A lightweight Devuan (sysvinit) based desktop OS that aims to run in 256 MB of RAM. English only.

![Screenshot](Screenshot.png)

<video src="TX OS.mp4" width="100%" controls muted autoplay loop></video>

The desktop, **txdesk**, is written from scratch in C (Xlib + Cairo): window manager, desktop icons, panel and start menu in one small program.
Apps: LXTerminal, Geany, NetworkManager (nmtui), BlueZ. More (Dillo, Firefox ESR, LibreOffice, ...) can be downloaded from the setup app.

System Requirements
- 256mb ram for ARM64 / 512mb ram for AMD64
- 4gb storage (sd card)
- 700mhz CPU for ARM64 / 750mhz CPU for AMD64

Supported Rasperry Pi Models
- Raspberry Pi 3A+/3B+/3B/CM3
- Raspberry Pi 4A/4B/CM4
(Raspberry Pi 5 Support Coming Soon)

## First run: txsetup
Opens automatically on first login. Open it again from the TX menu -> Setup.
- **Keyboard & time zone** (both modes): 28 keyboard layouts with a live typing test field, and a time zone list with **Detect automatically** (looks up your public IP, needs internet; pick manually when offline). The layout is applied immediately; the choice is saved with `txos-region` and, for a disk install, copied to the new system.
- **Run from RAM**: try TX OS without touching your disks. Pick "Load into RAM" in the boot menu to copy the whole system into memory (needs 1 GB+ of RAM).
- **Install to hard disk**: pick a disk (4 GB or more), it is erased and TX OS is installed with GRUB (BIOS and UEFI). Under the hood this runs `sudo /usr/local/sbin/txos-install /dev/sdX`.
- **Apps**: Dillo, PCManFM, MuPDF, Firefox ESR, LibreOffice are downloaded with apt. Apps that do not fit in the free space cannot be selected.
- **Background**: 8 colors, applied immediately and saved to `~/.config/txdesk/config` as `background=`.
In a live session, downloaded apps stay in RAM until you reboot. On an installed system they stay.

## txdesk
Title-bar windows (move, resize from the corner, minimize/maximize/close, double-click = maximize), Alt+Tab, Alt+F4,
taskbar, clock, Bluetooth and Wi-Fi indicators (click Wi-Fi -> nmtui), desktop icons (double-click), TX menu.

Optional settings in `~/.config/txdesk/config`:

    desktop=Notes|edit|geany
    menu=Browser|dillo
    menu=-
    menu=Log out|@quit

Icons: trash, terminal, edit, web, folder. Menu entries for programs that are not installed are hidden.

## Bluetooth
`/etc/init.d/txos.bluetooth.service` starts at boot:

    sudo service txos.bluetooth.service {start|stop|restart|toggle|status}

It starts bluetoothd, unblocks the radio and powers the adapter on, and writes `on`/`off` to `/run/txos-bluetooth.state`.
Click the Bluetooth icon in the panel to toggle it (crossed out when off). Pairing: TX menu -> Bluetooth Settings (`bluetoothctl`).
In VMware share your host Bluetooth adapter with the VM first (VM -> Removable Devices -> Bluetooth).

## Login
User `tx`, password `txos` (autologin on tty1). sudo uses the same password. Root password: `toor`.
