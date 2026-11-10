#!/usr/bin/env bash
# Remove the manual /opt + /etc drop-in installation.
#
# This is for the developer/manual install, not the AUR package. It does not
# touch /var/lib/fprint (enrolled prints) or PAM configuration.
set -euo pipefail

if [ "$(id -u)" -ne 0 ]; then
  echo "run with sudo: sudo bash $0" >&2
  exit 1
fi

DROPIN=/etc/systemd/system/fprintd.service.d/10-goodix55a4.conf

if systemctl is-active --quiet fprintd.service; then
  # Do not wait the full 90 s when fprintd is wedged in the client-vanish loop.
  timeout 5 systemctl stop fprintd.service >/dev/null 2>&1 || \
    systemctl kill -s SIGKILL fprintd.service >/dev/null 2>&1 || true
fi

rm -f "$DROPIN"
rmdir --ignore-fail-on-non-empty /etc/systemd/system/fprintd.service.d 2>/dev/null || true

rm -rf /opt/libfprint-goodix

# Manual rules used for user-space probes; fprintd itself runs as root and
# does not need them. The power rule was an optional local workaround.
rm -f /etc/udev/rules.d/70-goodix-55a4.rules
rm -f /etc/udev/rules.d/71-goodix-55a4-power.rules

systemctl daemon-reload || true
udevadm control --reload-rules || true

cat <<'EOF'
Removed:
  /etc/systemd/system/fprintd.service.d/10-goodix55a4.conf
  /opt/libfprint-goodix
  /etc/udev/rules.d/70-goodix-55a4.rules
  /etc/udev/rules.d/71-goodix-55a4-power.rules (if present)

Left untouched:
  /var/lib/fprint           enrolled prints
  /etc/pam.d/*              PAM configuration

After a reboot fprintd uses the stock libfprint again; 27c6:55a4 has no driver
until the package is installed.
EOF
