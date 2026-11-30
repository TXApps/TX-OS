# TX OS
Devuan (sysvinit) tabanli, 256 MB RAM hedefli hafif sistem. Masaustu **txdesk**: bu projede sifirdan yazilmis tek C programi
(Xlib + Cairo): pencere yoneticisi + masaustu ikonlari + alt panel + baslat menusu.
Uygulamalar: LXTerminal, Geany, Dillo, NetworkManager (nmtui).

## GitHub ile derleme
1. Klasoru GitHub reposuna push edin.
2. Actions -> Build TX OS ISO -> Run workflow (veya `git tag v0.1 && git push --tags`).
3. Artifacts -> TX-OS-iso altindan `TX-OS.iso` indirin.

## txdesk
Baslik cubuklu pencereler (tasi, kosedem boyutlandir, kucult/buyut/kapat, cift tik = buyut), Alt+Tab, Alt+F4,
gorev cubugu, saat, bluetooth/wifi gostergesi (wifi'ya tikla -> nmtui), masaustu ikonlari (cift tik), TX menusu.

Istege bagli ayar `~/.config/txdesk/config`:

    desktop=Notlar|edit|geany
    menu=Tarayici|dillo
    menu=-
    menu=Cikis|@quit

Ikonlar: trash, terminal, edit, web, folder.
Yerelde deneme: `make -C txdesk` sonra `Xephyr :2 &` ve `DISPLAY=:2 ./txdesk/txdesk`.
Kullanici `tx` (otomatik giris), root parolasi `toor`.

## Bluetooth
`/etc/init.d/txos.bluetooth.service` (Devuan sysvinit servisi; acilista otomatik baslar):

    sudo service txos.bluetooth.service {start|stop|restart|toggle|status}

bluetoothd'yi baslatir, radyoyu acar, adaptoru power-on yapar ve durumu `/run/txos-bluetooth.state` dosyasina yazar.
Paneldeki bluetooth ikonuna tiklayinca acip kapatir (kapaliyken ustu cizili). Eslestirme: TX menusu -> Bluetooth Settings
(`bluetoothctl`). Bazi adaptorler firmware ister (firmware-atheros, firmware-realtek, firmware-misc-nonfree).
