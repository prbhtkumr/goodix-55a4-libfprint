# libfprint-goodix55a4 (AUR package)

This package installs a private `libfprint` build for the **Goodix `27c6:55a4`**
fingerprint sensor only. It leaves `/usr/lib/libfprint-2.so.2` untouched;
`fprintd` loads the private library through a systemd drop-in.

## Supported machines (capabilities & limits)

**Works:**

- `27c6:55a4` sensors reporting `GF3208` or `GF3268` firmware strings
  (`GF32xx_RTSEC_APP_100xx`).
- Enrollment, verification, cancellation, and recovery through `fprintd`, PAM,
  GNOME, and KDE Plasma without editing `/etc/pam.d/`.
- `1.94.6-8` converts USB OUT transfers to async to fix the re-entry deadlock
  when a client vanishes mid-write. Physical-finger testing (including enrollment
  retries) and full system suspend/resume still need qualification on this build.
- Existing prints stay valid across updates in this patch series.

**Limitations:**

- **55a4-only:** built with `-Ddrivers=goodixtls55x4`. Any other fingerprint
  reader on the same machine will disappear from `fprintd` while this package is
  active.
- **No liveness detection:** single static frame only; do not rely on it as a
  sole authentication factor in high-risk environments.
- **TLS is not a security boundary:** provisioned units share a public whitebox
  key and an all-zero host PSK because the firmware requires TLS for image
  capture.
- **Archived upstream base:** built on top of `TheWeirdDev/libfprint`
  (`55b4-experimental`, pinned at `d1ca62a801aa565e67d1a2a47aaa7a33232b7990`),
  which is archived. This is a community-maintained package, not an upstream
  release.
- **Post-session sleep (1–7 s):** wait ≥5 s between chained `fprintd` commands.

Check your hardware first:

```sh
lsusb -d 27c6:55a4
```

## Install, upgrade, and remove

Build and install with `makepkg` (or an AUR helper):

```sh
makepkg -si
```

The package installs:

- `/usr/lib/libfprint-goodix55a4/libfprint-2.so.2*`
- `/usr/lib/systemd/system/fprintd.service.d/50-goodix55a4.conf`
- `/usr/lib/udev/hwdb.d/99-goodix55a4-autosuspend.hwdb`
- `/usr/share/doc/libfprint-goodix55a4/`

The install script reloads systemd and tries to restart `fprintd` so the new
library is loaded. Replug the sensor or reboot if the autosuspend override does
not take effect immediately.

If you previously installed manually under `/opt`, remove the old drop-in
`/etc/systemd/system/fprintd.service.d/10-goodix55a4.conf`. The package's
`ExecStart` already selects the packaged library, but the old drop-in can leave
`G_MESSAGES_DEBUG=all` enabled.

To remove cleanly (keeping enrolled prints in `/var/lib/fprint` and restoring
the distro `libfprint`, which has no `27c6:55a4` driver):

```sh
sudo pacman -R libfprint-goodix55a4
```

## One-time sensor provisioning

The driver expects the public Goodix "whitebox" PSK in NVM slot `0xbb010003`.
If the sensor has never been provisioned on Linux, activation fails PSK
verification. The package **never** runs provisioning automatically and never
writes keys.

NVM writes are permanent. Double-check `lsusb -d 27c6:55a4` and review the
upstream scripts first:

- **Key-only script:** `scripts/provision_psk.py` in
  <https://github.com/Hydrogell/goodix-27c6-55a4-fingerprint-linux> (pinned at
  `5e9081e3f7470ca70fc0f64c65459d9dbf3fde81`). It writes only slot `0xbb010003`
  using `goodix-fp-dump`'s `driver_55x4.write_psk(device)` and leaves firmware
  and Windows slot `0xbb010002` untouched.
- **Library helper:** `driver_55x4.py` in
  <https://github.com/goodix-fp-linux-dev/goodix-fp-dump> (MIT). **Do not** run
  `goodix-fp-dump`'s `run_55a4.py` expecting a key-only step — its `main()` can
  erase and flash sensor firmware if it does not match `TARGET_FIRMWARE`.

## Troubleshooting

### `Device was already claimed`

Close other fingerprint prompts first — another client can hold the reader.
Version `1.94.6-8` uses async USB OUT transfers to fix the re-entry deadlock
that could happen when a client vanished during a synchronous write.

If activation is cancelled just as TLS completes, the Goodix MCU can
re-enumerate on USB (322–451 ms in live tests; `1.94.6-8` recovered in ~1 s
with `fprintd` responsive). If the claim still persists, restarting `fprintd`
interrupts active scans and releases it:

```sh
sudo systemctl restart fprintd.service
```

The drop-in sets `TimeoutStopSec=5s`, so restarts do not wait the stock 90 s.
It intentionally omits `Restart=on-failure`: `fprintd` is D-Bus activated, so a
private library broken by an OpenCV/ABI update will not restart-loop.

### Broken after an OpenCV/OpenSSL update

This private library links the distro's OpenCV, OpenSSL, GLib, GUsb, etc. A
soname bump (for example OpenCV `.so.500` to `.so.501`) makes it unloadable.
The install script checks `ldd` and warns about missing libraries; rebuild and
reinstall with:

```sh
makepkg -Cfsi
```

### Other notes

- `G_MESSAGES_DEBUG` is off by default. Add a temporary drop-in when collecting
  logs, then remove it.
- Baked defaults: 24 enrollment stages and match threshold 24. Overrides:
  `GOODIX55X4_ENROLL_STAGES`, `GOODIX55X4_BZ3_THRESHOLD`,
  `GOODIX55X4_TOUCH_DIFF`, and `GOODIX55X4_MIN_CONTRAST`.
- See the main repository `README.md` for full onboarding, PAM FAQ, and
  provenance notes.

## Packaging maintenance

`libfprint-55a4-local-fixes.patch` in this directory is a copy of
`../../patches/libfprint-55a4-local-fixes.patch`, and `NOTICE` / `LICENSE`
mirror the repo root copies. Sync them, update `sha256sums` and `.SRCINFO`,
and bump `pkgrel` (or `pkgver` if the base libfprint version changes) when the
driver patch changes.
