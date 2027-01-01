# Goodix 27c6:55a4 Linux Driver Patch Set

This community patch adds Linux support for the Goodix **27c6:55a4**
fingerprint sensor as shipped in Lenovo ThinkBook, ThinkPad and IdeaPad
laptops. The chip reports itself as `GF3208` or `GF3268` depending on whether
its configuration survived the last reboot. It is a libfprint patch, so
enrolment and verification go through the fprintd and PAM stack you already
have.

The patch applies on top of a community driver stack: the
[Hydrogell/goodix-27c6-55a4-fingerprint-linux](https://github.com/Hydrogell/goodix-27c6-55a4-fingerprint-linux)
build harness at `5e9081e3f7470ca70fc0f64c65459d9dbf3fde81`, which in turn
builds TheWeirdDev's libfprint fork (`55b4-experimental`) at `d1ca62a`, home
of the Goodix TLS driver family and the SIGFM matcher. On top of that base,
[`patches/libfprint-55a4-local-fixes.patch`](patches/libfprint-55a4-local-fixes.patch)
carries the fixes in this repository (14 files, +2023/-303). This is a
community project extending upstream libfprint Goodix TLS support, informed by
USB protocol analysis and hardware observation for Linux interoperability.

### Check your hardware first

Confirm your laptop has the Goodix `27c6:55a4` USB reader before installing:

```sh
lsusb -d 27c6:55a4
```

If that prints nothing, this package is not for your sensor.

## Status

`1.94.6-6` completed fresh enrollment, verification, cancellation and recovery
on one reader (in dry-finger conditions, some single presses missed; offline
benchmarks across 2,309 real-image pairs confirmed no matcher regression vs.
`1.94.6-5`). `1.94.6-7` adds one-shot cancellation draining in the transport
layer so late `0x36`/`0x34`/`0x20` packets arriving during deactivation are
silently dropped instead of logging warnings or colliding with sleep.

`1.94.6-8` fixes a re-entry deadlock in synchronous USB OUT by sending
writes asynchronously. In a live test, clients vanished abruptly at delays
from 0–800 ms. Recovery took at most 293 ms, with no persistent stale claims.
Physical-finger testing, including enrollment retries, and system
suspend/resume still need qualification on this build. Repeat the
[guided check](#guided-hardware-check) before deployment.

**Existing prints keep their format.** Keypoints already store floating-point
coordinates, so this update requires no re-enrollment.

The driver retries a failed wake-up write once after a USB reset, unless
the operation was cancelled or the reader disconnected. The Arch package
also ships a separate hwdb override to disable runtime autosuspend for this
sensor. A runtime USB wake-up and a full system resume are separate tests.

## What the patch changes (vs. the pinned fork)

- **USB read model**: at most one bulk-IN URB in flight, issued on demand
  while a command awaits data. Stacked or perpetually-pending IN reads make
  this firmware answer `GET_IMAGE` with `REQUEST_TLS_CONNECTION` (0xd0), so the
  driver now *obeys* that too: it re-establishes TLS and retries the image
  request.
- **USB runtime-PM wake-reset**: a suspend/resume cycle can leave the
  firmware's bulk-OUT endpoint wedged when the system hwdb marks this device
  autosuspend-capable (`ID_AUTOSUSPEND=1`). Control transfers still answer in
  ~1 ms, but every command write is NAKed until a USB port reset, so fprintd
  activation died in state 0 (`transfer timed out` -> `enroll-unknown-error`)
  after any idle period. On that first failed write the driver resets the USB
  device (interface still claimed) and retries the wake-up NOP exactly once,
  which also restores it for subsequent activations.
- **Learned FDT thresholds**: read per-zone finger-detect thresholds from the
  sensor's own `FDT_MODE` reply (threshold = measured base >> 1) instead of
  trusting hardcoded constants that never fire.
- **Calibration stability guard**: re-probe finger detection on each 55a4
  background retry. Commit new thresholds when two frames agree. At the
  retry limit use the last frame and retain any confirmed thresholds.
- **LED and USB release**: keep the light steady between normal attempts.
  Cancellation requests LED-off before sleep. A close with the lamp still
  requested waits for LED-off and the sleep acknowledgement, with timeouts.
  Simply listing prints sends no LED commands.
- **SIGFM matching**: retain subpixel coordinates and ignore pairs closer
  than three pixels in either image. Clamp trigonometric inputs, compare
  rotations by absolute tolerance, and cap the work at 4,096 angles.
- **Image-quality gate (opt-in)**: a ridge-contrast stddev check on the
  squashed frame that rejects flat (sweaty/dry) captures with a *center-finger*
  retry rather than feeding them to the matcher. Off by default until
  calibrated on your unit (`GOODIX55X4_MIN_CONTRAST`).
- **Reassembly overflow cap**: the USB packet reassembly buffer now refuses
  streams that could never be a valid Goodix frame.
- **Input hardening**: everything a faulty or hostile sensor, or a corrupted
  stored print file, can hand the driver is checked before use.
  - Short TLS image payloads are rejected outright instead of being decoded
    past their end.
  - `TLS_DATA` frames shorter than the header they strip are refused.
  - The SIGFM print-blob deserializer bounds-checks every read and rejects
    oversized `vector`/`cv::Mat` allocations, closing the path where a crafted
    print file crashed fprintd on verify.
  - TLS failures surface as well-formed `GError`s, never half-built structs.
  - Per-enrollment serialization buffers are freed, plugging a leak of roughly
    10 MB into fprintd per enrolment.

  All of it is covered by [`tests/security/README.md`](tests/security/README.md).
- **Async lifecycle handling**:
  - **Verify stops no longer SIGABRT**: each capture's matcher data has
    exactly one owner, so tearing down a print can no longer free the same
    buffer twice.
  - **TLS teardown is synchronised**: the serve thread is joined before the
    SSL object is freed, so a sensor that disappears mid-handshake cannot be
    read after free. A failed sleep stage closes the TLS session before
    deactivation completes, so the next activation cannot trip an internal
    assertion.
  - **Every completion path completes**: a failed scan or write surfaces to
    fprintd as a session error (verify no longer just hangs), and failed
    activation or sleep stages run their callbacks rather than leaving the
    device claimed in ACTIVATING/DEACTIVATING.
  - **Leaks are plugged**: a cancelled read's `GError` and the matcher's
    per-capture sub-print allocation are freed.
- **Quiet logging and safe cancellation**: per-scan progress goes to the
  debug log (`G_MESSAGES_DEBUG=all`) instead of the journal. A scan cancelled
  while waiting to retry cannot wake up during device sleep, and an in-flight
  scan command cancelled during deactivation drains its trailing MCU ACK or
  reply once instead of logging unexpected-reply warnings or colliding with
  subsequent sleep commands.
- **Tunables**: environment knobs for enrollment stages, match threshold,
  touch-diff and contrast gates (table below). Defaults are based on earlier single-unit testing.

## Install

### Recommended: AUR package (`libfprint-goodix55a4`)

[`packaging/aur/`](packaging/aur/) builds the `libfprint-goodix55a4` package.
It pins the base fork by full commit, applies this repository's patch, and
installs a private libfprint under `/usr/lib/libfprint-goodix55a4/`. A systemd
drop-in points fprintd at it, and a late-sorting hwdb override keeps the
sensor out of runtime autosuspend (a precaution; the driver also recovers
without it). The distro's `/usr/lib/libfprint-2.so.2` is left untouched.

```sh
cd packaging/aur
makepkg -si
```

**Scope:** the private library is built with `-Ddrivers=goodixtls55x4`. It is
for machines where 27c6:55a4 is the fingerprint reader. It does not contain the
distro's other drivers, so other fingerprint readers will disappear from
fprintd while this package is active. Do not install it on a machine that needs
a different reader.

The package does not provision the sensor; the one-time step below is still
required. To remove the package cleanly (preserving enrolled prints and
restoring the distro's `libfprint`):

```sh
sudo pacman -R libfprint-goodix55a4
```

After a system OpenCV or OpenSSL soname upgrade, rebuild and reinstall with
`makepkg -Cfsi`. See [`packaging/aur/README.md`](packaging/aur/README.md) for
upgrade, removal, and packaging-maintenance notes.

### One-time sensor provisioning (requires root, either install method)

**Read the upstream provisioning scripts before running them.** They write a
fixed, publicly-known "whitebox" key blob into the sensor's NVM (slot
`0xbb010003`) so the sensor accepts the driver's TLS-PSK handshake. The key is
not device-specific and not derived from anyone's hardware: it has shipped in
[goodix-fp-dump](https://github.com/goodix-fp-linux-dev/goodix-fp-dump) for years. NVM writes
are permanent, though, so double-check `lsusb -d 27c6:55a4` first. The C
driver never writes keys itself: it only verifies and refuses to activate if
the expected key is absent (if you have never provisioned this sensor on Linux,
activation will fail on PSK verification until you run the upstream one-time
provisioning step).

Then enrol and verify normally:

```sh
fprintd-enroll
fprintd-verify
```

### Desktop & PAM setup

Installing this driver does **not** edit `/etc/pam.d/`. On KDE Plasma and
GNOME, enroll your fingers in System Settings or with `fprintd-enroll` for
fingerprint unlock alongside password entry.

On Arch Linux, Plasma uses `kde-fingerprint` for screen unlock. SDDM login
uses a separate PAM service, `sddm`, which includes `system-login` and then
`system-auth`. Enrollment alone does not enable fingerprint authentication
for SDDM, `sudo`, or Polkit. Read the [PAM FAQ](#faq) before adding
`pam_fprintd.so` to a shared stack, as it can delay password prompts.

### Alternative: manual build (developers)

Use this to hack on the driver or on a non-Arch system. It builds through the
[Hydrogell/goodix-27c6-55a4-fingerprint-linux](https://github.com/Hydrogell/goodix-27c6-55a4-fingerprint-linux)
wrapper. Review the pinned [setup script](https://github.com/Hydrogell/goodix-27c6-55a4-fingerprint-linux/blob/5e9081e3f7470ca70fc0f64c65459d9dbf3fde81/setup.sh)
before running it. It also installs Python reference tools in a virtual environment.
At the pinned commit that repository ships an LGPL-2.1 `LICENSE` file; this
repository links to it rather than vendoring it (see [`NOTICE`](NOTICE)).

Install the build dependencies for your distribution. The commands include
fprintd and the Python bindings for the guided check.

**Debian / Ubuntu**

```sh
sudo apt install git meson ninja-build gcc g++ cmake pkg-config libglib2.0-dev \
    libgusb-dev libusb-1.0-0-dev libnss3-dev libssl-dev libcairo2-dev libpixman-1-dev \
    libgudev-1.0-dev libopencv-dev doctest-dev python3-venv python3-dev python3-gi fprintd
```

**Fedora**

```sh
sudo dnf install git meson ninja-build gcc gcc-c++ cmake pkgconf-pkg-config \
    libgusb-devel libusb1-devel nss-devel openssl-devel cairo-devel glib2-devel \
    opencv-devel libgudev-devel pixman-devel doctest-devel python3-devel python3-gobject fprintd
```

**Arch Linux**

```sh
sudo pacman -S --needed base-devel git meson ninja cmake glib2-devel libgusb \
    libusb nss openssl cairo pixman libgudev opencv doctest python python-gobject fprintd
```

Build as a regular user. The wrapper runs a temporary export of the pinned
scripts with our patch. It keeps the editable sources under a colon-free
sibling directory. Set `GX55A4_WORKROOT` to change that location. Use Ninja
for incremental builds. Rerunning setup with `--force` discards unstaged
edits to tracked files in the libfprint source tree.

```sh
./scripts/setup-community.sh
TREE="${GX55A4_WORKROOT:-../gx55a4-work}/goodix-27c6-55a4-fingerprint-linux/work/twd-libfprint"
ninja -C "$TREE/build"
"$TREE/build/libfprint/sigfm/sigfm-tests"
```

The build uses a local `opencv4.pc` alias on OpenCV 5 systems. It disables
Meson's udev rules and hwdb generation to avoid requiring `udev.pc` on
Ubuntu 26.04 and later. The Arch package still installs its own hwdb override.

**Optional manual install on systemd** — use only for a 55a4-only setup.
Keep a password login available. Close fingerprint prompts first. Check
that the following private directory and drop-in are available for this
driver. These commands replace files at those paths and restart fprintd.

```sh
dest=/opt/libfprint-goodix/lib64
sudo install -Dm755 "$TREE/build/libfprint/libfprint-2.so.2.0.0" "$dest/libfprint-2.so.2"
sudo install -d /etc/systemd/system/fprintd.service.d
printf '[Service]\nEnvironment=LD_LIBRARY_PATH=%s\n' "$dest" |
    sudo tee /etc/systemd/system/fprintd.service.d/10-goodix55a4.conf
if command -v restorecon >/dev/null; then sudo restorecon -R /opt/libfprint-goodix; fi
sudo systemctl daemon-reload
sudo systemctl restart fprintd.service
fprintd-list "$USER"
```

Follow the [one-time provisioning notes](#one-time-sensor-provisioning-requires-root-either-install-method)
before enrollment. On Fedora, keep SELinux enforcing. An isolated denial
reading `nr_hugepages` can come from OpenCV's allocator falling back to normal
pages. This install leaves policy and audit logging unchanged. Inspect other
denials with `sudo ausearch -m AVC -ts recent` if the service fails.

To roll back, review [the removal script](scripts/uninstall-manual-install.sh)
and run `sudo bash scripts/uninstall-manual-install.sh`. It removes the
private directory, drop-in and two optional manual udev rules. It preserves
enrollments and PAM settings. The next service start uses the distro library
unless another override is installed.

## Guided hardware check

With one Goodix 55X4 reader and an existing enrollment, run
[`./scripts/test-hardware.py`](scripts/test-hardware.py) in a desktop terminal
as your usual user. It needs Python 3 and PyGObject (`python-gobject` on Arch).
Use `--check` to claim, list and release the reader without scanning. The full
run takes several minutes and tests the installed driver through fprintd.
It leaves system settings alone.

Follow the prompts for centered, shifted and wrong-finger presses, cancellation
and recovery. The optional enrollment **adds a real login finger** after you
type its name. It stays enrolled. The script never deletes prints. A brief
touch may trigger a retry. A retry followed by completion confirms recovery
at the fprintd level, but the status alone cannot identify which driver or
image-processing check requested it. Suspend manually when prompted and
unlock with your password. To do just the enrollment and suspend/resume
checks later, run `./scripts/test-hardware.py --follow-up`. This creates a
separate log and leaves the original results unchanged.

Each run saves a private log under `${XDG_STATE_HOME:-~/.local/state}/goodix-55a4/`
with finger names, timings, statuses and selected journal diagnostics when
available. It saves no images or templates in the log. Exit 0 means all
scheduled checks passed, 1 means a failure or missing coverage, and 2 means
the run stopped early. Review journal warnings separately.

## Security test suite

`tests/security/` contains libFuzzer + ASan/UBSan harnesses for the
patch's security-sensitive paths (USB reassembly and receive parsers, TLS
image ingest, SIGFM print-blob deserialization, TLS error conversion).
They build against a clang sanitizer build of the tree:

```sh
TREE=../gx55a4-work/goodix-27c6-55a4-fingerprint-linux/work/twd-libfprint
PKG_CONFIG_PATH=../gx55a4-work/pkgconfig-compat${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH} \
CC=clang CXX=clang++ meson setup "$TREE/build-asan" "$TREE" \
    -Db_sanitize=address,undefined -Db_lundef=false -Ddoc=false -Dintrospection=false \
    -Ddrivers=goodixtls55x4 -Dinstalled-tests=false -Dudev_rules=disabled -Dudev_hwdb=disabled
ninja -C "$TREE/build-asan"
tests/security/run.sh verify
```

After a system OpenCV or OpenSSL update, rebuild the sanitizer tree before
running the suite (`meson setup --reconfigure "$TREE/build-asan" "$TREE"` with
the same `PKG_CONFIG_PATH`, then `ninja -C "$TREE/build-asan"`). A stale build
fails every target with `error while loading shared libraries`, which is a
build problem, not a test failure.

## Enrollment guidance (this sensor is small)

The 55a4 captures a small part of the fingertip. Each stage adds coverage.
These historical results from one GF3208 predate the subpixel matcher.
The samples are too small to estimate error rates.

| configuration | False Accepts | True Matches |
|---|---|---|
| 16 stages, threshold 72 (old defaults) | - | ~2/8 |
| 16 stages, threshold 24 | 0/11 | 1/6 |
| **24 stages, threshold 24 (current defaults)** | **0/6** | **6/6** |

For better coverage, vary finger angle and position across the 24 stages
(up/down/left/right/center). Lift fully between touches. Keep the default
threshold while checking placement.

## Tunables

Read once per fprintd process start, so restart fprintd after changing.

| env var | default | meaning |
|---|---|---|
| `GOODIX55X4_ENROLL_STAGES` | `24` (clamp 4..32) | enrollment stages (coverage) |
| `GOODIX55X4_BZ3_THRESHOLD` | `24` (whole number 12..100, otherwise 24) | SIGFM match threshold; the effective value is logged with `G_MESSAGES_DEBUG=all` |
| `GOODIX55X4_TOUCH_DIFF` | `300` | mean abs diff from baseline to accept a frame as a touch |
| `GOODIX55X4_MIN_CONTRAST` | `0.0` (disabled) | min ridge-contrast stddev; the stddev is printed per capture (`G_MESSAGES_DEBUG=all`) to calibrate the floor |

## Known behaviour

- After the last operation of a session the sensor re-enumerates 1-7 s later
  (post-session sleep). Chained fprintd commands with zero gap can race this
  and fail with a libusb error; >=5 s between commands avoids it.
- The chip reports its family string state-dependently (`GF3208` after a fresh
  boot vs `GF3268` when configuration persisted); both firmware strings are
  accepted.
- No liveness/presentation-attack detection: single static frame, no swipe
  dynamics. Do not use as your sole authentication factor in hostile
  environments.
- The host-to-sensor TLS session is not a security boundary. The sensor's key
  is the public "whitebox" value every provisioned unit shares, and the host
  side of the handshake uses a fixed all-zero PSK (see
  [`docs/HARDWARE-NOTES.md`](docs/HARDWARE-NOTES.md)). It exists because the
  firmware refuses to return images without it; it does not protect image
  data from anyone who can observe or impersonate the USB device.

## FAQ

**Why am I asked for a fingerprint *and* a password (lock screen, login,
`sudo`), or why does password entry stall ~30 s before prompting?**

This is PAM configuration, not the driver. It happens when
`pam_fprintd.so` sits in the *same* PAM stack as `pam_unix`, typically an
`auth sufficient pam_fprintd.so` line added to the shared `system-auth`
file (a widely suggested tweak for "fingerprint login"). PAM authenticates
strictly serially within one stack: the fingerprint module runs first and
waits for a scan (defaults per `pam_fprintd(8)`: 30 s timeout, 3 tries)
before the password module is even reached. The same module's man
page states that simultaneous methods require *separate* PAM stacks.
Desktop environments already do exactly that for lock-screen
fingerprints: KDE's kscreenlocker, for instance, ships its own dedicated
`kde-fingerprint` PAM service that runs *beside* the password service, so
either method alone unlocks.

Inspect the active Arch authentication rules and their includes. A local
service file takes precedence over the vendor file of the same name.
Listing services explicitly avoids matching backup files.

```sh
for service in kde kde-fingerprint sddm sudo polkit-1 \
               system-local-login system-login system-auth; do
    file=/etc/pam.d/$service
    [ -e "$file" ] || file=/usr/lib/pam.d/$service
    [ -f "$file" ] && grep -HnE '^[[:space:]]*(-?auth[[:space:]]|@include[[:space:]])' "$file"
done
```

Follow any additional includes on your system. If a local change added
`pam_fprintd.so` to the shared password stack, reverting that change can
restore immediate password prompts while preserving Plasma fingerprint
unlock. Keep a working administrator session open when changing PAM.

**Why does `fprintd-verify` say `Device was already claimed`?**

Close other fingerprint prompts first. Another client can hold the reader
even when listing prints still works. Earlier builds could also deadlock
if a client disappeared during a synchronous USB OUT transfer. The
asynchronous writes in `1.94.6-8` fix that re-entry deadlock. See
[Status](#status) for the live recovery results and remaining hardware checks.

If activation is cancelled just as TLS completes, the Goodix MCU can
re-enumerate on USB. In live tests, `27c6:55a4` reconnected 322–451 ms
later and `1.94.6-8` recovered in about a second. `fprintd` stayed responsive.

If the reader stays busy, restarting fprintd can release the claim.
This interrupts active fingerprint operations.

```sh
sudo systemctl restart fprintd.service
```

The Arch package sets `TimeoutStopSec=5s` to bound the wait for shutdown.

## Continuous integration

[CI](.github/workflows/ci.yml) checks tracked files for captures, compares
the packaged patch and notices, verifies checksums and regenerates Arch
metadata. It checks shell scripts, compiles Python, runs the simulated
reader tests and builds the pinned fork with SIGFM tests on Arch, Ubuntu
and Fedora. Ubuntu also runs the sanitizer suite. These jobs need no reader.

## Repository layout

```
patches/libfprint-55a4-local-fixes.patch    the driver patch (the actual product)
scripts/setup-community.sh                  pinned, reproducible build wrapper
scripts/uninstall-manual-install.sh         remove the manual /opt + drop-in install
docs/HARDWARE-NOTES.md                      USB protocol, register and field notes
docs/descriptors-55a4.txt                   live USB descriptor dump of the sensor
packaging/aur/                              55a4-only AUR package skeleton
tests/security/                             security fuzzing and regression suites
SECURITY.md                                 threat model and vulnerability reporting
LICENSE                                     LGPL-2.1-or-later
NOTICE                                      third-party attributions
```

## Credits & provenance

See [`NOTICE`](NOTICE). The heavy lifting is upstream's: the libfprint Goodix
TLS driver family (Alexander Meiler, Matthieu Charette, Alireza S.N. and
contributors), the SIGFM matcher (Matthieu Charette, Natasha England-Elbro),
TheWeirdDev's fork carrying the 55b4/55a4 support, the Hydrogell build
harness, and goodix-fp-dump's public protocol research and provisioning tooling.

## License

LGPL-2.1-or-later; see [LICENSE](LICENSE). The patch modifies and is
distributed together with LGPL-2.1+ code, so applying it to the pinned fork
produces an LGPL-2.1+ library.
