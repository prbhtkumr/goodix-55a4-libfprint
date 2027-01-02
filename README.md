# Goodix 27c6:55a4 Linux Driver Patch Set

Community Linux driver patch for the **Goodix `27c6:55a4`** fingerprint
sensor found in several Lenovo ThinkBook, ThinkPad, and IdeaPad laptops. It
plugs into the standard `fprintd` and PAM stack, so enrollment, verification,
and desktop unlock work the way your distro already expects.

> **Before installing, check two things:**
>
> 1. Run `lsusb -d 27c6:55a4`. If it prints nothing, this driver is **not** for
>    your sensor.
> 2. This builds a **55a4-only** private `libfprint` (`-Ddrivers=goodixtls55x4`).
>    If your machine has a different fingerprint reader alongside it, that
>    other reader will disappear from `fprintd` while this package is active.

This repository distributes a patch set
([`patches/libfprint-55a4-local-fixes.patch`](patches/libfprint-55a4-local-fixes.patch),
**14 files, +2294/-421**) on top of pinned community sources — see
[Related repositories & provenance](#related-repositories--provenance) below for
exact commits, licenses, and how this repo relates to upstream projects.

---

## Capabilities (What Works)

### For everyday users

- **Standard Linux stack:** enroll and verify through `fprintd-enroll`,
  `fprintd-verify`, GNOME Settings, or KDE Plasma System Settings.
- **No automatic PAM edits:** installing or removing the package never modifies
  `/etc/pam.d/`.
- **Safe side-by-side install:** installs a private library (under
  `/usr/lib/libfprint-goodix55a4/` on Arch, or `/opt/libfprint-goodix/lib64/` for
  the manual build) and leaves the distro's system `libfprint` untouched.
- **Clean rollback:** removing the AUR package or running the manual uninstall
  script restores the distro `libfprint` while keeping enrolled prints intact.
- **Both firmware strings accepted:** handles `GF3208` and `GF3268`
  (`GF32xx_RTSEC_APP_100xx`) regardless of whether sensor config survived the
  last reboot.
- **Existing prints stay valid:** updates in this patch series keep the existing
  floating-point SIGFM print format, so no re-enrollment is needed between
  releases.
- **Per-unit tuning:** environment overrides for enrollment stages, match
  threshold, touch sensitivity, and an opt-in ridge-contrast gate (see
  [Tunables](#tunables)).

### Reliability, matching, and hardening (vs. the pinned base fork)

- **Asynchronous USB OUT (`1.94.6-8`):** replaces synchronous bulk-OUT writes
  with async transfers (`fpi_usb_transfer_submit`). Fixes a re-entry deadlock
  when an `fprintd` client vanishes mid-write, and passes the activation
  cancellable directly so an aborted activation is interrupted immediately.
- **On-demand bulk-IN & `0xd0` recovery:** keeps at most one bulk-IN URB in
  flight, issued only while a command awaits data. If the firmware still replies
  to `GET_IMAGE` with `REQUEST_TLS_CONNECTION` (`0xd0`), the driver re-handshakes
  TLS and retries the image request.
- **One-shot cancellation draining (`1.94.6-7`):** late `0x36`/`0x34`/`0x20`
  packets arriving during deactivation are drained once silently instead of
  logging warnings or colliding with sleep commands.
- **USB runtime-PM wake-reset:** if bulk-OUT comes back wedged after runtime
  suspend/resume, the first failed wake-up write triggers a USB port reset
  (interface still claimed) and retries the wake-up NOP once, unless cancelled
  or disconnected. The Arch package also ships a late-sorting hwdb override to
  disable runtime autosuspend for `27c6:55a4`.
- **Learned FDT thresholds & calibration guard:** reads per-zone finger-detect
  thresholds from the sensor's `FDT_MODE` reply (`base >> 1`) instead of relying
  on hardcoded 55b4 constants. Re-probes during calibration retries, commits new
  thresholds when two frames agree, and retains confirmed thresholds on retry
  exhaustion.
- **LED & ordered shutdown:** keeps the LED steady between normal attempts,
  requests LED-off on cancellation before sleep, waits (with timeouts) for
  LED-off and sleep ACKs on close when the lamp was requested on, and skips LED
  commands for claim-only sessions like listing prints.
- **Subpixel, bounded SIGFM matching:** retains floating-point coordinates,
  ignores pairs closer than 3 px in either image, clamps trigonometric inputs,
  compares rotations by absolute tolerance, and caps angle hypotheses at 4,096.
- **Input, memory, and lifecycle hardening:**
  - rejects short TLS image payloads and `TLS_DATA` frames shorter than their
    9-byte header;
  - caps USB packet reassembly to prevent unbounded buffering;
  - bounds-checks SIGFM print-blob deserialization and rejects oversized
    `vector`/`cv::Mat` allocations;
  - fixes TLS `GError` construction, frees per-enrollment serialization buffers
    (~10 MB leak per enrollment), and frees cancelled-read errors and sub-print
    allocations;
  - enforces single ownership of capture `SigfmImgInfo` data (fixes verify-stop
    `SIGABRT` double-free);
  - joins the TLS serve thread before freeing `SSL`, closes TLS on failed sleep,
    and ensures failed activation/scan/sleep paths always invoke their
    completion callbacks;
  - keeps per-scan progress in debug logs (`G_MESSAGES_DEBUG=all`) instead of
    spamming the journal.
- **Automated verification:** sanitizer/fuzz suite (`tests/security/`, 8 targets
  covering ASan/UBSan/libFuzzer) and [CI](.github/workflows/ci.yml) covering
  Arch, Ubuntu, and Fedora builds plus source/metadata checks — no sensor needed.

### Current verification status by build

| Build | What has been verified | Still needs hardware check |
|---|---|---|
| `1.94.6-6` | Fresh enrollment, verification, cancellation, and recovery on one `GF3208`/`GF3268` reader (in dry-finger conditions, some single presses missed). Offline benchmarks across 2,309 real-image pairs showed no matcher regression vs. `1.94.6-5`. | — |
| `1.94.6-7` | Added one-shot cancel draining for late `0x36`/`0x34`/`0x20` packets and unexpected `TLS_DATA` guarding, covered by `F6` (`test_receive_teardown.c`). | — |
| `1.94.6-8` (current) | Async USB OUT conversion covered by `F8` (`test_async_out.c`) and CI. Live client-vanish tests at 0–800 ms delays recovered in ≤293 ms with no persistent stale claims; cancel-during-TLS USB re-enumeration (322–451 ms) recovered in ~1 s with `fprintd` responsive. | Physical-finger testing (including enrollment retries) and full system suspend/resume on this build. Run the [guided hardware check](#6-verify-your-unit-optional) before relying on it daily. |

---

## Limitations & Known Issues (What This Driver Does Not Do)

### Hardware & security limitations

- **No liveness / presentation-attack detection:** matching uses a single static
  frame with no swipe or liveness dynamics. Do **not** rely on this sensor as
  your sole authentication factor in high-risk environments.
- **Host-to-sensor TLS is not a security boundary:** provisioned units share a
  publicly known "whitebox" key blob in NVM, and the host side uses a fixed
  all-zero PSK. TLS exists only because the firmware refuses to return images
  without it; it does **not** protect image data from someone who can observe
  or impersonate the USB device. See [`SECURITY.md`](SECURITY.md) and
  [`docs/HARDWARE-NOTES.md`](docs/HARDWARE-NOTES.md).
- **One-time NVM provisioning is required and permanent:** the C driver never
  writes keys to the sensor. On an unprovisioned sensor, activation fails PSK
  verification until you run the separate one-time provisioning step (below).
- **Small sensor area & dry-finger sensitivity:** `108×88` px captures only a
  small patch of fingertip. Dry fingers or narrow touches can miss on single
  presses; vary finger angle and position across all 24 enrollment stages.
- **Dual-boot coexistence is minimally tested:** key-only provisioning writes
  slot `0xbb010003` and leaves Windows's slot `0xbb010002` untouched. That was
  observed working once in a Windows VM passthrough check, not repeatedly tested
  across many laptops or Windows updates.

### Operational & compatibility limitations

- **Single-reader (`55a4`) only:** the private library compiles only
  `goodixtls55x4`. Other fingerprint readers on the same machine will disappear
  from `fprintd` while it is active.
- **Post-session USB re-enumeration (1–7 s):** after the last operation of a
  session, the sensor enters sleep and re-enumerates 1–7 s later. Chained
  `fprintd` commands with zero gap can hit a libusb error; wait **≥5 s** between
  commands.
- **Suspend/resume vs. runtime PM:** a runtime USB wake-up and a full system
  suspend/resume are separate paths. Full system suspend/resume still needs
  qualification on `1.94.6-8`.
- **Arch private library requires rebuilds after ABI updates:** the package
  links your system's OpenCV, OpenSSL, GLib, and GUsb. When an OpenCV or OpenSSL
  soname bumps, `fprintd` cannot load the private library until you rebuild and
  reinstall (`makepkg -Cfsi`).
- **Limited accuracy statistics:** historical accuracy numbers come from a small
  sample on one unit prior to the subpixel matcher. They are not large enough
  to estimate real-world FAR/FRR.
- **Image-quality contrast gate ships disabled:** `GOODIX55X4_MIN_CONTRAST`
  defaults to `0.0` (off) until calibrated on your own unit. Until enabled,
  dry/flat captures show up as low match scores instead of explicit
  *center-finger* retries.
- **Desktop/PAM wiring is manual:** installing this driver does not configure
  SDDM, GDM, `sudo`, or Polkit. Adding `pam_fprintd.so` to a shared stack like
  `system-auth` can cause 30-second password-prompt delays (see [FAQ](#faq)).
- **State-dependent chip string:** the chip reports `GF3208` after a fresh boot
  and `GF3268` when configuration persisted. Both are accepted and expected.

### Upstream & maintenance limitations

- **Archived base fork:** the pinned base fork (`TheWeirdDev/libfprint`, branch
  `55b4-experimental`) is archived upstream. This repository is a
  community-maintained patch set, not an official upstream `libfprint` release.
- **Watch out for `goodix-fp-dump`'s `run_55a4.py`:** unlike the standalone
  key-only `scripts/provision_psk.py` in `Hydrogell`, `goodix-fp-dump`'s
  `run_55a4.py` can **erase and flash sensor firmware** if the version does not
  match its `TARGET_FIRMWARE`. See [Step 3](#3-one-time-sensor-provisioning)
  before running anything.

---

## Quick-Start Onboarding

Follow these steps in order. Keep a normal password login available throughout.

### 1. Confirm your hardware

```sh
lsusb -d 27c6:55a4
```

You should see one line for `27c6:55a4`. If it prints nothing, stop — this
driver is not for your laptop. Also confirm you do not rely on a second
fingerprint reader on the same machine.

### 2. Install the driver

#### Option A — Arch Linux / AUR package (recommended)

[`packaging/aur/`](packaging/aur/) builds `libfprint-goodix55a4` against the
pinned `TheWeirdDev/libfprint` commit, applies this repo's patch, installs the
private library under `/usr/lib/libfprint-goodix55a4/`, adds a systemd drop-in
for `fprintd`, and installs a late-sorting hwdb override to disable runtime
autosuspend for `27c6:55a4`.

```sh
cd packaging/aur
makepkg -si
```

If you previously installed manually under `/opt`, remove the old drop-in
`/etc/systemd/system/fprintd.service.d/10-goodix55a4.conf` so it does not leave
`G_MESSAGES_DEBUG=all` enabled (see [`packaging/aur/README.md`](packaging/aur/README.md)).

After a future OpenCV or OpenSSL soname upgrade, rebuild and reinstall with:

```sh
cd packaging/aur
makepkg -Cfsi
```

#### Option B — Manual build (Debian / Ubuntu / Fedora / Arch / developers)

This builds in a colon-free sibling directory using an isolated export of
[Hydrogell/goodix-27c6-55a4-fingerprint-linux](https://github.com/Hydrogell/goodix-27c6-55a4-fingerprint-linux)
at `5e9081e3f7470ca70fc0f64c65459d9dbf3fde81` with this repo's patch. Override
the build location with `GX55A4_WORKROOT` if desired.

1. Review the pinned upstream
   [`setup.sh`](https://github.com/Hydrogell/goodix-27c6-55a4-fingerprint-linux/blob/5e9081e3f7470ca70fc0f64c65459d9dbf3fde81/setup.sh)
   before running it. It clones `TheWeirdDev/libfprint` and `goodix-fp-dump`
   (pinned at `cc43bb3b3154a0bccc0412ae024013c7e1923139`) and installs Python
   reference tools into a virtual environment.

2. Install build dependencies for your distro:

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

3. Build as a regular user (rerunning with `--force` discards unstaged edits
   to tracked files in the `libfprint` work tree):

   ```sh
   ./scripts/setup-community.sh
   TREE="${GX55A4_WORKROOT:-../gx55a4-work}/goodix-27c6-55a4-fingerprint-linux/work/twd-libfprint"
   ninja -C "$TREE/build"
   "$TREE/build/libfprint/sigfm/sigfm-tests"
   ```

   The build creates a local `opencv4.pc` alias on OpenCV 5 systems and disables
   Meson's udev rules/hwdb generation so Ubuntu 26.04+ does not require
   `udev.pc`. (The Arch package still installs its own hwdb override.)

4. **Optional manual systemd install** (55a4-only setups; close fingerprint
   prompts first and keep a password login available):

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

   On Fedora, keep SELinux enforcing. An isolated denial reading `nr_hugepages`
   can come from OpenCV's allocator falling back to normal pages; this install
   leaves SELinux policy unchanged. Check other denials with
   `sudo ausearch -m AVC -ts recent` if `fprintd` fails.

### 3. One-time sensor provisioning

The C driver never writes keys to the sensor — it only verifies the expected
key and refuses to activate if it is missing. If this sensor has **never** been
provisioned on Linux before, activation will fail PSK verification until you
perform a one-time NVM write (requires root).

> **Read the script first, and use the key-only script — not `run_55a4.py`.**
>
> - The standalone, key-only script is
>   [`scripts/provision_psk.py`](https://github.com/Hydrogell/goodix-27c6-55a4-fingerprint-linux/blob/5e9081e3f7470ca70fc0f64c65459d9dbf3fde81/scripts/provision_psk.py)
>   in `Hydrogell/goodix-27c6-55a4-fingerprint-linux`. It writes **only** the
>   publicly known "whitebox" key blob into NVM slot `0xbb010003` (using
>   `goodix-fp-dump`'s `driver_55x4.write_psk(device)`), without touching sensor
>   firmware or Windows's slot `0xbb010002`.
> - **Do not** run `goodix-fp-dump`'s `run_55a4.py` expecting a key-only step:
>   its `driver_55x4.main()` erases and flashes firmware if the sensor firmware
>   does not match `TARGET_FIRMWARE` (`GF3268_RTSEC_APP_10041`).
> - NVM writes are permanent. Double-check `lsusb -d 27c6:55a4` and stop
>   `fprintd` before running `provision_psk.py`.

If you used Option B, `setup-community.sh` already placed `provision_psk.py`
alongside `driver_55x4.py` inside
`${GX55A4_WORKROOT:-../gx55a4-work}/goodix-27c6-55a4-fingerprint-linux/work/goodix-fp-dump/`.
Review it before running with that directory's `.venv/bin/python`. If you used
Option A, inspect `scripts/provision_psk.py` and `driver_55x4.py` in those two
upstream repositories before deciding how to run them (the AUR package never
runs provisioning automatically).

The whitebox blob is a fixed, publicly known value shipped in
[goodix-fp-dump](https://github.com/goodix-fp-linux-dev/goodix-fp-dump) — it is
not device-specific and not derived from anyone's hardware.

### 4. Enroll and verify

```sh
fprintd-enroll
# Wait at least 5 seconds before chaining another fprintd command.
fprintd-verify
```

**Tip for reliable enrollment:** the sensor is small (`108×88` px). Across the
24 stages, lift fully between touches and vary angle and position (center, up,
down, left, right) so the template covers the whole fingertip pad.

### 5. Desktop & PAM setup

Installing this driver does **not** edit `/etc/pam.d/`.

- **KDE Plasma / GNOME:** enroll fingers in System Settings or with
  `fprintd-enroll`. On Arch Linux, Plasma lock-screen unlock already uses a
  separate `kde-fingerprint` PAM service alongside password unlock.
- **SDDM, `sudo`, and Polkit:** enrollment alone does not enable fingerprint
  authentication for them. On Arch, `sddm` includes `system-login` and then
  `system-auth`. Read the [PAM FAQ](#faq) before adding `pam_fprintd.so` to a
  shared stack, because serial stacks delay password prompts by ~30 s.

### 6. Verify your unit (optional)

With one Goodix 55X4 reader and an existing enrollment, run
[`./scripts/test-hardware.py`](scripts/test-hardware.py) in a desktop terminal
as your regular user (requires Python 3 and PyGObject / `python-gobject`):

- `./scripts/test-hardware.py --check` — claim, list, and release without scanning.
- `./scripts/test-hardware.py` — full guided check (centered, shifted, and
  wrong-finger presses, cancellation, recovery, optional enrollment, and manual
  suspend/resume). The optional enrollment **adds a real login finger** after
  you type its name and never deletes prints.
- `./scripts/test-hardware.py --follow-up` — run only the enrollment and
  suspend/resume checks later.

Each run writes a private log under
`${XDG_STATE_HOME:-~/.local/state}/goodix-55a4/` containing finger names,
timings, statuses, and selected journal diagnostics — **no** images or
templates. Exit codes: `0` all scheduled checks passed, `1` failure or missing
coverage, `2` stopped early.

---

## Uninstall & Rollback

Enrolled prints in `/var/lib/fprint` and `/etc/pam.d/*` are left untouched by
both methods.

**Arch Linux (AUR package):**

```sh
sudo pacman -R libfprint-goodix55a4
```

**Manual build (`/opt` + `/etc` drop-in):**

Review [`scripts/uninstall-manual-install.sh`](scripts/uninstall-manual-install.sh),
then run:

```sh
sudo bash scripts/uninstall-manual-install.sh
```

---

## Enrollment Guidance & Tunables

### Historical single-unit results

These historical results from one `GF3208` unit **predate the subpixel
matcher**. The samples are too small to estimate real-world error rates, but
they show why 24 stages became the default:

| Configuration | False Accepts | True Matches |
|---|---|---|
| 16 stages, threshold 72 (old defaults) | — | ~2/8 |
| 16 stages, threshold 24 | 0/11 | 1/6 |
| **24 stages, threshold 24 (current defaults)** | **0/6** | **6/6** |

### Tunables

Read **once per `fprintd` process start**, so restart `fprintd` after changing
them (for example, via a systemd drop-in under
`/etc/systemd/system/fprintd.service.d/`).

| Environment variable | Default | Meaning |
|---|---|---|
| `GOODIX55X4_ENROLL_STAGES` | `24` (clamped `4..32`) | Number of enrollment stages (coverage). |
| `GOODIX55X4_BZ3_THRESHOLD` | `24` (integer `12..100`, else `24`) | SIGFM match threshold; effective value is logged under `G_MESSAGES_DEBUG=all`. |
| `GOODIX55X4_TOUCH_DIFF` | `300` | Mean absolute diff from baseline required to accept a frame as a touch. |
| `GOODIX55X4_MIN_CONTRAST` | `0.0` (disabled) | Minimum ridge-contrast stddev; per-capture stddev is logged under `G_MESSAGES_DEBUG=all` to calibrate the floor. |

---

## FAQ

**Why am I asked for a fingerprint *and* a password, or why does password entry stall ~30 s?**

That is PAM configuration, not the driver. It happens when `pam_fprintd.so` is
placed in the *same* PAM stack as `pam_unix` (commonly `auth sufficient
pam_fprintd.so` added to shared `system-auth`). PAM runs one stack serially:
`pam_fprintd` waits for a scan (defaults per `pam_fprintd(8)`: 30 s timeout,
3 tries) before the password module runs. Simultaneous fingerprint-or-password
entry requires *separate* PAM stacks (like KDE's `kde-fingerprint` alongside
`kde`).

Inspect the active Arch rules and their includes (keep an administrator session
open before editing anything under `/etc/pam.d/`):

```sh
for service in kde kde-fingerprint sddm sudo polkit-1 \
               system-local-login system-login system-auth; do
    file=/etc/pam.d/$service
    [ -e "$file" ] || file=/usr/lib/pam.d/$service
    [ -f "$file" ] && grep -HnE '^[[:space:]]*(-?auth[[:space:]]|@include[[:space:]])' "$file"
done
```

**Why does `fprintd-verify` say `Device was already claimed`?**

Close other fingerprint prompts first — another client can hold the reader even
when listing prints succeeds. Builds before `1.94.6-8` could also deadlock if a
client vanished during a synchronous USB OUT write; `1.94.6-8` fixes that
re-entry deadlock with async writes.

If activation is cancelled just as TLS completes, the Goodix MCU can
re-enumerate on USB (322–451 ms in live tests; `1.94.6-8` recovered in ~1 s
with `fprintd` responsive). If the reader still stays busy, restarting `fprintd`
interrupts active operations and releases the claim (the Arch drop-in sets
`TimeoutStopSec=5s`):

```sh
sudo systemctl restart fprintd.service
```

**How do I collect debug logs without keeping them on permanently?**

Add a temporary drop-in with `Environment=G_MESSAGES_DEBUG=all`, run
`sudo systemctl daemon-reload && sudo systemctl restart fprintd.service`,
reproduce the issue, inspect `journalctl -u fprintd -n 100 --no-pager`, and then
remove the drop-in.

**Why did `fprintd` stop working after an Arch system update?**

An OpenCV or OpenSSL soname bump invalidates the private library's shared
library links. Rebuild and reinstall from `packaging/aur/` with
`makepkg -Cfsi`.

---

## Related Repositories & Provenance

Every external repository referenced in this project was reviewed against its
pinned commit / public metadata:

| Repository | Pinned ref / status | License | Role & verified notes |
|---|---|---|---|
| [`TheWeirdDev/libfprint`](https://github.com/TheWeirdDev/libfprint) | `55b4-experimental` @ `d1ca62a801aa565e67d1a2a47aaa7a33232b7990` (**archived**; branch tip later moved to `6de80f8`) | LGPL-2.1+ | Base libfprint fork providing `goodixtls`, `goodix55x4`, and `sigfm`. `sidevesh`'s PR #4 (host-side finger-detect polling) is **open and unmerged** upstream and adapted in-source. |
| [`TheWeirdDev/libfprint-goodix55b4-milan`](https://github.com/TheWeirdDev/libfprint-goodix55b4-milan) | Not used in this patch (tested separately @ `195ca9d`) | LGPL-2.1+ | The archived `TheWeirdDev/libfprint` README directs `55b4` users here and states it does not support `55a4`; the Milan repo later added `27c6:55a4` support in `v1.94.100.m11` (Dec 2026). Standalone `probe_55x4.py`, `enroll`, and `verify` passed on our `GF3268_RTSEC_APP_10063` (`0x00220ca1`) unit (sensor LED stayed off; full `fprintd` and suspend/resume qualification pending). |
| [`Hydrogell/goodix-27c6-55a4-fingerprint-linux`](https://github.com/Hydrogell/goodix-27c6-55a4-fingerprint-linux) | `5e9081e3f7470ca70fc0f64c65459d9dbf3fde81` (active; includes okedialf PR #7 `7f06625` merged as `9040065`) | LGPL-2.1 | Build harness (`setup.sh` runs `git checkout -- .` in `work/twd-libfprint` and sets up a Python venv), community protocol docs, standalone key-only `scripts/provision_psk.py`, and `scripts/research/` probes. Local patch also adapts fixes from commit `6209d11fe78e7fa6a562ed874d7dbf05bc7fc186`. Not vendored here beyond adapted hunks — see [`NOTICE`](NOTICE). |
| [`goodix-fp-linux-dev/goodix-fp-dump`](https://github.com/goodix-fp-linux-dev/goodix-fp-dump) | `cc43bb3b3154a0bccc0412ae024013c7e1923139` (active; pinned by Hydrogell's `setup.sh`) | MIT | Protocol research and `driver_55x4.py` (`DEVICE_CONFIG`, `PSK_WHITE_BOX`, `PMK_HASH`, `VALID_FIRMWARE`, `write_psk(device)`). Does **not** ship `provision_psk.py` or standalone 55a4 provisioning docs; its README marks the tool very unstable, and `run_55a4.py` can **erase and flash firmware**. |
| Upstream `libfprint` | Via pinned fork | LGPL-2.1+ | Core `FpImageDevice`/async USB/assembler framework, `goodix511` sibling driver, and `elan` origin of `squash_frame_linear`. |
| OpenCV / OpenSSL | System packages (not redistributed) | Apache-2.0 | OpenCV provides SIFT/`BFMatcher`; OpenSSL provides the localhost TLS-PSK server. |

---

## For Developers & Contributors

### Security test suite

[`tests/security/`](tests/security/README.md) contains 8 libFuzzer + ASan/UBSan
harnesses covering USB reassembly and receive parsers, TLS image ingest, SIGFM
print-blob deserialization, TLS error conversion, `SigfmImgInfo` ownership,
disconnect teardown / cancel-drain / shutdown ordering, TLS socket deadlines,
and asynchronous USB OUT completions.

```sh
TREE=../gx55a4-work/goodix-27c6-55a4-fingerprint-linux/work/twd-libfprint
PKG_CONFIG_PATH=../gx55a4-work/pkgconfig-compat${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH} \
CC=clang CXX=clang++ meson setup "$TREE/build-asan" "$TREE" \
    -Db_sanitize=address,undefined -Db_lundef=false -Ddoc=false -Dintrospection=false \
    -Ddrivers=goodixtls55x4 -Dinstalled-tests=false -Dudev_rules=disabled -Dudev_hwdb=disabled
ninja -C "$TREE/build-asan"
tests/security/run.sh verify
```

After a system OpenCV or OpenSSL update, reconfigure and rebuild
`build-asan` first; a stale build fails every target with
`error while loading shared libraries`.

### Continuous integration

[CI](.github/workflows/ci.yml) rejects tracked capture files, compares the
mirrored AUR patch and notices, verifies PKGBUILD checksums, regenerates Arch
`.SRCINFO`, runs ShellCheck, compiles Python, runs the simulated reader tests,
and builds the pinned fork with `sigfm-tests` on Arch, Ubuntu, and Fedora.
Ubuntu also runs the sanitizer suite. No sensor is required.

### Reporting issues

Please use the GitHub issue templates for bug reports and laptop hardware
compatibility reports, and read [`SECURITY.md`](SECURITY.md) for security
issues. **Never attach raw fingerprint images, `.pgm`/`.raw` captures, USB
`.pcap` traces, or `otp.bin` dumps.**

### Repository layout

```
patches/libfprint-55a4-local-fixes.patch    the driver patch (14 files, +2294/-421)
scripts/setup-community.sh                  pinned, reproducible developer build wrapper
scripts/test-hardware.py                    guided hardware qualification via fprintd
scripts/uninstall-manual-install.sh         remove the manual /opt + drop-in install
docs/HARDWARE-NOTES.md                      USB protocol, register, and implementation notes
docs/descriptors-55a4.txt                   live USB descriptor dump of the sensor
packaging/aur/                              55a4-only AUR package skeleton
tests/security/                             ASan/UBSan/libFuzzer regression harnesses (F1–F8)
tests/ci/                                   CI build and source-integrity checks
SECURITY.md                                 threat model and vulnerability reporting
LICENSE                                     LGPL-2.1-or-later
NOTICE                                      third-party attributions
```

## License

LGPL-2.1-or-later; see [`LICENSE`](LICENSE). The patch modifies and is
distributed together with LGPL-2.1+ code, so applying it to the pinned fork
produces an LGPL-2.1+ library. Third-party attributions are in
[`NOTICE`](NOTICE).
