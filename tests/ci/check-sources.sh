#!/usr/bin/env bash
set -euo pipefail

# Use Git's index with Git pathspecs even for non-ASCII or multiline names.
captures=$(git ls-files -- ':(icase)*.pcap' ':(icase)*.pcapng' ':(icase)*.pgm' \
    ':(icase)*.raw' ':(icase,glob)**/otp.bin')
if [[ -n $captures ]]; then
    printf 'Tracked captures or device data:\n%s\n' "$captures" >&2
    exit 1
fi

cd packaging/aur
cmp ../../patches/libfprint-55a4-local-fixes.patch libfprint-55a4-local-fixes.patch
cmp ../../LICENSE LICENSE
cmp ../../NOTICE NOTICE

declare -a source sha256sums
source ./PKGBUILD
[[ ${#source[@]} == "${#sha256sums[@]}" && ${sha256sums[0]} == SKIP ]]
for i in "${!source[@]}"; do
    if (( i > 0 )); then
        printf '%s  %s\n' "${sha256sums[i]}" "${source[i]}" | sha256sum --check
    fi
done
