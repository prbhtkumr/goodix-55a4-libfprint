#!/usr/bin/env bash
# Build the community 55a4 driver in developer mode (keeps its work/ tree so it
# can be edited and rebuilt). Read-only towards the sensor and the system:
# no sudo, no installs, no NVM writes. System install afterwards is a separate,
# consented step (see README.md).
#
# See README.md for Arch, Fedora and Debian/Ubuntu build dependencies.
set -euo pipefail

FORCE_RESET="${GX55A4_FORCE_RESET:-0}"
for arg in "$@"; do
    case "$arg" in
        --force) FORCE_RESET=1 ;;
        *) echo "usage: $0 [--force]" >&2; exit 2 ;;
    esac
done

UPSTREAM=https://github.com/Hydrogell/goodix-27c6-55a4-fingerprint-linux
# Includes the Ubuntu udev metadata fix (okedialf, Hydrogell PR #7).
PIN="${PIN:-5e9081e3f7470ca70fc0f64c65459d9dbf3fde81}"

here="$(cd "$(dirname "$0")/.." && pwd)"

# The upstream tree must live in a colon-free directory: python -m venv
# refuses colon paths outright, PKG_CONFIG_PATH splits them at the colon, and
# other tooling will keep biting, so the entire upstream build tree lives in
# a sibling dir next to this repository. Override: GX55A4_WORKROOT.
workroot="${GX55A4_WORKROOT:-$(cd "$here/.." && pwd)/gx55a4-work}"
case "$workroot" in
    *:*) echo "ERROR: workroot must not contain ':': $workroot" >&2; exit 1 ;;
esac
mkdir -p "$workroot"
workroot="$(cd "$workroot" && pwd)"
repo="$workroot/goodix-27c6-55a4-fingerprint-linux"

if [ ! -d "$repo/.git" ]; then
    git clone "$UPSTREAM" "$repo"
fi
git -C "$repo" fetch --quiet origin

# Verify essential host build dependencies
for cmd in meson ninja pkg-config glib-mkenums python3; do
    command -v "$cmd" >/dev/null 2>&1 || { echo "ERROR: Missing build dependency: $cmd" >&2; exit 1; }
done
pkg-config --exists glib-2.0 libusb-1.0 || { echo "ERROR: Missing pkg-config deps: glib-2.0 or libusb-1.0" >&2; exit 1; }

# Arch ships OpenCV 5 as `opencv5.pc`; the patch's libfprint/sigfm/meson.build
# hardcodes dependency('opencv4'). No opencv4 package exists in Arch repos, so
# alias the .pc locally (nothing installed system-wide). Remove once the base
# fork or the patch names the opencv dep version-agnostically.
compat_pc="$workroot/pkgconfig-compat"
if ! pkg-config --exists opencv4 && pkg-config --exists opencv5; then
    mkdir -p "$compat_pc"
    cp "$(pkg-config --variable=pcfiledir opencv5)/opencv5.pc" "$compat_pc/opencv4.pc"
    export PKG_CONFIG_PATH="$compat_pc${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
fi
pkg-config --print-errors --modversion opencv4

# Guard against data loss: Hydrogell's setup.sh runs `git checkout -- .` inside
# work/twd-libfprint before reapplying the patch, which would silently discard
# local developer edits unless the user explicitly opts in.
twd_tree="$repo/work/twd-libfprint"
if [ -d "$twd_tree/.git" ] && [ "$FORCE_RESET" != "1" ]; then
    if [ -n "$(git -C "$twd_tree" status --porcelain --untracked-files=no)" ]; then
        cat >&2 <<EOF
ERROR: $twd_tree has modified tracked files.
Upstream setup.sh runs 'git checkout -- .' and would discard your local edits.
Commit/save your patch first, or re-run with --force (or GX55A4_FORCE_RESET=1)
if you intentionally want to reset the work tree.
EOF
        exit 1
    fi
fi

# Older runs left the wrapper's tracked patch modified. Export the pinned
# scripts in isolation so upgrades never overwrite edits in that checkout.
harness="$(mktemp -d "$workroot/.harness.XXXXXXXX")"
trap 'rm -rf -- "$harness"' EXIT
git -C "$repo" archive "$PIN" setup.sh scripts patches | tar -x -C "$harness"
# setup.sh pins only a fresh clone. A reused checkout must match too.
base=$(sed -nE 's/^FORK_REV="([a-f0-9]{40})"$/\1/p' "$harness/setup.sh")
if [[ -d "$twd_tree/.git" && $(git -C "$twd_tree" rev-parse HEAD) != "$base" ]]; then
    echo "ERROR: expected libfprint at $base. Use a fresh GX55A4_WORKROOT." >&2
    exit 1
fi
# Keep the printed paths and build products valid after removing the export.
sed -i 's|^WORK="\$REPO/work"$|WORK="$GX55A4_BUILD_WORK"|' "$harness/setup.sh"
grep -Fxq 'WORK="$GX55A4_BUILD_WORK"' "$harness/setup.sh"
cp "$here/patches/libfprint-55a4-local-fixes.patch" "$harness/patches/55a4-driver.patch"

echo "== building at $PIN (this also clones TheWeirdDev/libfprint 55b4-experimental) =="
(cd "$harness" && GX55A4_BUILD_WORK="$repo/work" ./setup.sh)

cat <<EOF

Build tree ready: $repo
Next steps (each is a separate, consented step; see README.md before running
any privileged install or one-time NVM provisioning):
  AUR install (preferred): see packaging/aur/README.md
  manual install / probe : see README.md
  enrol / verify         : fprintd-enroll && fprintd-verify
EOF
