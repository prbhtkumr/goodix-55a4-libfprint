# libfprint-goodix55a4 (AUR package)

This package installs a private libfprint build for the Goodix **27c6:55a4**
fingerprint sensor only. It does not touch `/usr/lib/libfprint-2.so.2`; fprintd
loads it through a systemd drop-in.

## Supported machines

This package is for machines where the 27c6:55a4 is the fingerprint reader.
The private library is built with `-Ddrivers=goodixtls55x4`; it does not contain
the distro's other fingerprint drivers. If the machine has another fingerprint
reader, that reader will disappear from fprintd while this package is active.

The upstream libfprint fork this patch is based on is archived. This is a
community-maintained package, not an upstream release.

## Install

Build and install with the AUR helper or `makepkg`:

```sh
makepkg -si
```

The package installs:

- `/usr/lib/libfprint-goodix55a4/libfprint-2.so.2*`
- `/usr/lib/systemd/system/fprintd.service.d/50-goodix55a4.conf`
- `/usr/lib/udev/hwdb.d/99-goodix55a4-autosuspend.hwdb`
- `/usr/share/doc/libfprint-goodix55a4/`

The install script reloads systemd and tries to restart fprintd so the new
library is loaded. Replug the sensor or reboot if the autosuspend override does
not take effect immediately.

If you previously installed manually, remove the old drop-in
`/etc/systemd/system/fprintd.service.d/10-goodix55a4.conf`. The package's
`ExecStart` already selects the packaged library, but the old drop-in can still
leave `G_MESSAGES_DEBUG=all` enabled.

## One-time sensor provisioning

The driver expects the public Goodix "whitebox" PSK to be present in the
sensor's NVM. If the sensor was not provisioned before, activation fails.
Provisioning writes NVM permanently; read the upstream instructions and do it
only on the intended device:

<https://github.com/goodix-fp-linux-dev/goodix-fp-dump>

The package does not run provisioning automatically and does not write keys.

## Troubleshooting: `Device was already claimed`

Close other fingerprint prompts first. Version `1.94.6-8` uses asynchronous
USB OUT transfers to fix the re-entry deadlock that could occur when a client
disappeared during a synchronous write. Another client can still hold the
reader. If the claim persists, restarting fprintd interrupts active scans
and can release it.

```sh
sudo systemctl restart fprintd.service
```

If activation is cancelled just as TLS completes, the Goodix MCU can
re-enumerate on USB. In live tests, `27c6:55a4` reconnected 322–451 ms
later and `1.94.6-8` recovered in about a second. `fprintd` stayed responsive.

The drop-in sets `TimeoutStopSec=5s`, so the restart should not wait the stock
90 seconds. It does not set `Restart=on-failure`: fprintd is D-Bus activated, so
a private library broken by an OpenCV/ABI update must not restart-loop; the next
client request starts it again.

## Other notes

- `G_MESSAGES_DEBUG` is not enabled by default. Add a separate drop-in when
  collecting logs.
- The driver's baked defaults are 24 enrollment stages and a match threshold of
  24. `GOODIX55X4_ENROLL_STAGES`, `GOODIX55X4_BZ3_THRESHOLD`,
  `GOODIX55X4_TOUCH_DIFF`, and `GOODIX55X4_MIN_CONTRAST` remain per-unit
  overrides.
- The driver has no liveness/presentation-attack detection.
- On removal, the drop-in is removed and fprintd falls back to the distro
  libfprint, which has no 27c6:55a4 driver.

## Packaging maintenance

`libfprint-55a4-local-fixes.patch` in this directory is a copy of
`../../patches/libfprint-55a4-local-fixes.patch`. Sync it and bump `pkgrel`
(or `pkgver` if the base libfprint version changes) when the driver patch
changes.

**Rebuild after ABI updates.** This private library links the distro's OpenCV,
OpenSSL, GLib, GUsb, etc. An OpenCV soname bump (for example `.so.500` to
`.so.501`) makes the installed library unloadable until the package is rebuilt.
The install script checks `ldd` and warns about missing dependencies, but the
fix is always to rebuild and reinstall the package.
