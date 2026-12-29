#!/usr/bin/env bash
set -euo pipefail

tree="$RUNNER_TEMP/libfprint"
options=(-Ddrivers=goodixtls55x4 -Dintrospection=false -Ddoc=false
         -Dinstalled-tests=false -Dudev_rules=disabled -Dudev_hwdb=disabled)

if [[ $1 == verify ]]; then
    # Reuse the exact source tree checked and built in the release step.
    CC=clang CXX=clang++ meson setup "$tree/build-asan" "$tree" "${options[@]}" \
        -Db_sanitize=address,undefined -Db_lundef=false
    ninja -C "$tree/build-asan"
    GX55A4_TREE="$tree" tests/security/run.sh verify
    exit 0
fi

rev=$(sed -nE 's|^source=\("git\+https://github\.com/TheWeirdDev/libfprint\.git#commit=([0-9a-f]{40})"$|\1|p' packaging/aur/PKGBUILD)
[[ $rev =~ ^[0-9a-f]{40}$ ]] || { echo "Missing or invalid PKGBUILD pin" >&2; exit 1; }
git init -q "$tree"
git -C "$tree" fetch --depth=1 https://github.com/TheWeirdDev/libfprint.git "$rev"
git -C "$tree" checkout --detach FETCH_HEAD
[[ $(git -C "$tree" rev-parse HEAD) == "$rev" ]]
patch="$PWD/patches/libfprint-55a4-local-fixes.patch"
git -C "$tree" apply --check "$patch"
git -C "$tree" apply "$patch"

# Match the package's OpenCV 5 alias on Arch.
if ! pkg-config --exists opencv4 && pkg-config --exists opencv5; then
    cp "$(pkg-config --variable=pcfiledir opencv5)/opencv5.pc" "$RUNNER_TEMP/opencv4.pc"
    export PKG_CONFIG_PATH="$RUNNER_TEMP${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
fi
# Match makepkg's effective -O2. Meson's release preset alone uses -O3,
# where GCC 16 diagnoses an inlined std::vector::erase in binary.hpp.
meson setup "$tree/build" "$tree" -Doptimization=2 -Ddebug=false "${options[@]}"
ninja -C "$tree/build"
test -f "$tree/build/libfprint/libfprint-2.so.2.0.0"
"$tree/build/libfprint/sigfm/sigfm-tests"
