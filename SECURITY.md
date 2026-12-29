# Security Policy

## Scope and threat model

`libfprint-goodix55a4` runs inside `fprintd` (typically as `root`), processes
untrusted bytes from a USB device, and deserializes stored SIGFM print blobs
from disk. Security-relevant bugs in this repository include:

- Memory safety issues (out-of-bounds reads/writes, use-after-free, double-free,
  integer overflow, unbounded allocation) in USB reassembly/protocol parsers,
  TLS image ingest, SIGFM deserialization/matching, or lifecycle teardown.
- Crashes, hangs, or denial-of-service defects in `fprintd` triggered by
  malformed USB frames or corrupted print blobs.
- Packaging or install-script privilege/path-safety issues.

### Explicit hardware and protocol non-goals

The following are inherent properties of the Goodix `27c6:55a4` hardware and
public provisioning protocol, not vulnerabilities in this patch set:

- **Host-to-sensor TLS is not a confidentiality boundary.** Provisioned units
  use the publicly known Goodix "whitebox" key blob in NVM and an all-zero
  host PSK because the firmware requires TLS before returning images. It does
  not defend against a physical USB attacker or rogue device.
- **No liveness / presentation-attack detection.** The driver matches single
  static frames without swipe or liveness dynamics. Do not rely on this sensor
  as a sole authentication factor in high-risk environments.

## Reporting a vulnerability

Please do **not** open a public GitHub issue for suspected security
vulnerabilities.

1. Use **GitHub Private Vulnerability Reporting** (Security tab -> *Report a
   vulnerability*) if enabled on the repository, or
2. Email the maintainer directly at `hi@prbhtkumr.xyz` with a clear description,
   affected commit/package version, and minimal reproduction steps.

**Never include raw fingerprint images, `.pgm`/`.raw` captures, USB `.pcap`
traces, or `otp.bin` dumps in reports.**

## Regression and sanitizer suite

Memory-safety and lifecycle invariants are continuously exercised by the
ASan/UBSan and libFuzzer targets in [`tests/security/README.md`](tests/security/README.md).
