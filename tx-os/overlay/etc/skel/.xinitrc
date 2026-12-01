# keyboard layout chosen in txsetup (/etc/default/keyboard)
[ -r /etc/default/keyboard ] && . /etc/default/keyboard
[ -n "$XKBLAYOUT" ] && setxkbmap -layout "$XKBLAYOUT" ${XKBVARIANT:+-variant "$XKBVARIANT"}
# first-run setup wizard
[ -f "$HOME/.config/txdesk/setup-done" ] || ( sleep 1; txsetup ) &
exec txdesk
