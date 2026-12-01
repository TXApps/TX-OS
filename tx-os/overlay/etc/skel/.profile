if [ -z "$DISPLAY" ] && [ "$(tty)" = "/dev/tty1" ]; then
  rm -f "$HOME/.Xauthority"*
  exec startx
fi

