#!/usr/bin/env python3
"""Guided Goodix 55a4 qualification via the system fprintd service."""

import argparse
import logging
import os
import re
import subprocess
import sys
import tempfile
import time
from collections import Counter
from contextlib import contextmanager
from pathlib import Path

from gi.repository import Gio, GLib


FINGERS = [f"{hand}-{digit}" for hand in ("right", "left")
           for digit in ("index-finger", "middle-finger", "thumb", "ring-finger", "little-finger")]
RETRIES = {"enroll-retry-scan", "enroll-finger-not-centered", "enroll-remove-and-retry",
           "enroll-swipe-too-short", "enroll-too-fast"}
SETTLE = 8
log = logging.info


def proxy(kind, path):
    obj = Gio.DBusProxy.new_for_bus_sync(
        Gio.BusType.SYSTEM, Gio.DBusProxyFlags.NONE, None, "net.reactivated.Fprint",
        path, "net.reactivated.Fprint." + kind, None)
    obj.set_default_timeout(15000)
    return obj


def reader():
    # Sleep after a session can change the device's object path.
    paths = proxy("Manager", "/net/reactivated/Fprint/Manager").GetDevices()
    if not paths:
        raise RuntimeError("NoSuchDevice – fprintd sees no reader")
    if len(paths) != 1:
        raise RuntimeError("Expected exactly one fingerprint reader")
    dev = proxy("Device", paths[0])
    name = dev.get_cached_property("name")
    if not name or name.unpack() != "Goodix TLS Fingerprint Sensor 55X4":
        raise RuntimeError(f"Unexpected reader at {paths[0]} ({name})")
    log("Goodix 55X4 %s", paths[0])
    return dev


def action(dev, finger, mode):
    """Wait for a terminal status, or deliberately stop a pending verification."""
    enroll = mode == "enroll"
    events = []
    loop = GLib.MainLoop()
    terminal = None

    def status(_dev, _sender, name, args):
        nonlocal terminal, last
        if name == "VerifyFingerSelected" and not enroll:
            selected, = args.unpack()
            logging.debug("Comparing against %s", selected)
            if selected != finger:
                terminal = "wrong-template"
                loop.quit()
            return
        if name != ("EnrollStatus" if enroll else "VerifyStatus"):
            return
        result, done = args.unpack()
        last = time.monotonic()
        events.append(result)
        log("  %s%s", result, " (done)" if done else "")
        if done:
            terminal = result
            loop.quit()
        elif mode == "cancel":
            loop.quit()
        elif enroll and result == "enroll-stage-passed":
            n = events.count(result)
            if n == 1 and not RETRIES.intersection(events):
                print("Lift. Now brush VERY briefly with the same finger and lift immediately.")
                print("Wait up to 20 s for a retry. If nothing happens, resume normal presses.")
            else:
                print(f"Stage {n} passed. Lift fully, shift slightly, then press again.")
        else:
            print("Lift fully, then press normally again.")

    def tick():
        now = time.monotonic()
        if now - last >= 45 or now - start >= limit:
            loop.quit()
        return GLib.SOURCE_CONTINUE

    handler = dev.connect("g-signal", status)
    limit = {"enroll": 240, "verify": 35, "cancel": 3}[mode]
    try:
        if enroll:
            dev.EnrollStart("(s)", finger, timeout=60000)
        else:
            dev.VerifyStart("(s)", finger)
        try:
            start = last = time.monotonic()
            if mode == "cancel":
                log("Verification started. Keep clear for three seconds.")
            else:
                log("Ready. Press %s now, then lift fully.", finger if enroll else "as instructed")
            timer = GLib.timeout_add(100, tick)
            try:
                loop.run()
            finally:
                GLib.source_remove(timer)
        finally:
            if enroll:
                dev.EnrollStop()
            else:
                dev.VerifyStop()
    finally:
        dev.disconnect(handler)
    if mode == "cancel" and not events and not terminal:
        # VerifyStart and VerifyStop both returned successfully.
        return "cancelled", events
    return terminal or ("unexpected-status" if mode == "cancel" else "timeout"), events


@contextmanager
def claimed_reader():
    dev = reader()
    try:
        dev.Claim("(s)", "")
    except GLib.Error as exc:
        if Gio.DBusError.get_remote_error(exc) == "net.reactivated.Fprint.Error.AlreadyInUse":
            log("Close other fingerprint prompts. If the claim persists and nobody is scanning,")
            log("run sudo systemctl restart fprintd.service before starting a new test.")
        raise
    try:
        yield dev
    finally:
        dev.Release()


def scan(finger, mode):
    with claimed_reader() as dev:
        existing = dev.ListEnrolledFingers("(s)", "")
        if mode == "enroll" and finger in existing:
            raise RuntimeError(f"Refusing to replace {finger}")
        if mode != "enroll" and finger not in existing:
            raise RuntimeError(f"Missing enrollment for {finger}")
        return action(dev, finger, mode)


def sleep_clock():
    # CLOCK_BOOTTIME includes time suspended. CLOCK_MONOTONIC excludes it.
    return time.clock_gettime(time.CLOCK_BOOTTIME) - time.monotonic()


def diagnostics(since):
    # Keep only selected measurements and fault labels, never a full debug log.
    metrics = r"Image contrast stddev: [0-9.]+|sigfm score [0-9]+/[0-9]+|Reporting retry during enroll"
    # The pinned fork spells "expect" as "excpect" in its unexpected-reply warning.
    warnings = (r"(Invalid protocol command|Didn't exc?pect a reply for command): 0x[0-9a-f]{2}|"
                r"already claimed|timed out|"
                r"GLib[^ ]*-CRITICAL|assertion failed|segfault|core-dump|Failed with result")
    pattern = metrics + "|" + warnings
    try:
        result = subprocess.run(
            ["journalctl", "-q", "--no-pager", "-u", "fprintd.service", "-o", "short-unix",
             "--since", f"@{since}", "--grep", pattern, "--case-sensitive=no"],
            capture_output=True, text=True, timeout=10)
    except (OSError, subprocess.TimeoutExpired):
        log("Journal unavailable.")
        return
    found = False
    counts = Counter()
    for line in result.stdout.splitlines():
        stamp, _, message = line.partition(" ")
        match = re.search(pattern, message, re.I)
        if match and re.fullmatch(r"[0-9]+\.[0-9]+", stamp):
            logging.debug("journal %s %s", stamp, match.group())
            if re.fullmatch(warnings, match.group(), re.I):
                counts[match.group()] += 1
            found = True
    for warning, count in counts.items():
        log("Journal warning – %s (%d)", warning, count)
    if not found:
        log("No matching journal data visible. Debug metrics are normally disabled.")


def qualify(results, follow_up=False):
    existing = reader().ListEnrolledFingers("(s)", "")
    log("Already enrolled – %s", ", ".join(existing))
    primary = next((f for f in FINGERS if f in existing), None)
    if not primary:
        raise RuntimeError("An existing enrollment is required")
    unused = [f for f in FINGERS if f not in existing]
    ready = 0

    def trial(label, instruction, finger=primary, mode="verify", expected="verify-match"):
        nonlocal ready
        log("\n%s – %s", label, instruction)
        if ready > time.monotonic():
            print("Waiting for USB re-enumeration…")
            time.sleep(max(0, ready - time.monotonic()))
        input("Press Enter with the reader clear. Wait for the prompt. ")
        start = time.monotonic()
        try:
            outcome, events = scan(finger, mode)
        except (GLib.Error, RuntimeError) as exc:
            results.append((label, "ERROR", str(exc)))
            raise
        end = time.monotonic()
        ready = end + SETTLE
        mark = "PASS" if outcome == expected else "FAIL"
        results.append((label, mark, outcome))
        log("%s  %s  %.1f s", mark, outcome, end - start)
        if expected == "verify-no-match" and outcome == "verify-match":
            raise RuntimeError("Unexpected match. Confirm which finger touched the reader before proceeding.")
        if mark == "FAIL" and outcome != "verify-no-match":
            raise RuntimeError(f"Stopped after {outcome}")
        return events

    center = f"Use the center of your {primary} pad with normal pressure."
    if follow_up:
        log("Follow-up only – enrollment and suspend/resume. Earlier results are unchanged.")
    else:
        if not unused:
            raise RuntimeError("No unused finger for the negative control")
        wrong = "left-index-finger" if "left-index-finger" in unused else unused[-1]
        unused.remove(wrong)
        log("Use %s for genuine scans and %s for the negative control.", primary, wrong)
        log("Clean the reader with a dry cloth. Keep the same finger condition across trials.")
        condition = input("Finger condition [normal/dry/damp, Enter for normal] ").strip() or "normal"
        if condition not in ("normal", "dry", "damp"):
            raise RuntimeError("Expected normal, dry or damp")
        log("Finger condition – %s", condition)
        for i in range(1, 4):
            trial(f"Centered {i}", center)
            trial(f"Shifted {i}", f"Move {primary} about 2 mm sideways. Keep pressure the same.")
            trial(f"Wrong finger {i}", f"Touch with {wrong} only.", expected="verify-no-match")
        trial("Cancel", "Do not touch the sensor.", mode="cancel", expected="cancelled")
        trial("Recovery", center)

    new = unused[0] if unused else None
    if new:
        log("\nOptional fresh enrollment adds %s to your account for future authentication.", new)
        log("It stays enrolled. No prints are deleted. Use only that finger and vary placement.")
    if new and input(f"Type {new} to enroll it, or Enter to skip. ").strip() == new:
        events = trial("Fresh enrollment", f"Use {new}. Follow the stage prompts.",
                       new, "enroll", "enroll-completed")
        observed = RETRIES.intersection(events)
        results.append(("fprintd retry", "PASS" if observed else "UNTESTED",
                        "retry then completion" if observed else "no retry observed"))
        trial("Fresh verification", f"Center {new}.", new)
        trial("Original verification", center)
    else:
        results.append(("Enrollment and retry", "SKIP", "no new print added"))

    print("\nSave your work. Use the desktop menu to suspend, then wake and unlock with a password.")
    before = sleep_clock()
    input("After resuming press Enter, or press Enter now to skip. ")
    elapsed = sleep_clock() - before
    if elapsed >= 1:
        log("Detected %.1f s suspended.", elapsed)
        ready = time.monotonic() + SETTLE
        trial("After resume", center)
    else:
        results.append(("After resume", "SKIP", "no suspend detected"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--check", action="store_true", help="claim, list and release without scanning")
    modes.add_argument("--follow-up", action="store_true", help="only enrollment and suspend/resume")
    args = parser.parse_args()
    if os.geteuid() == 0:
        parser.error("Run as your desktop user without sudo")
    if not args.check and not sys.stdin.isatty():
        parser.error("Use an interactive terminal")
    directory = Path(os.getenv("XDG_STATE_HOME") or Path.home() / ".local/state") / "goodix-55a4"
    directory.mkdir(mode=0o700, parents=True, exist_ok=True)
    fd, path = tempfile.mkstemp(prefix="hardware-", suffix=".log", dir=directory)
    console = logging.StreamHandler(sys.stdout)
    console.setLevel(logging.INFO)
    console.setFormatter(logging.Formatter("%(message)s"))
    logging.basicConfig(level=logging.DEBUG, format="%(created).3f %(message)s",
                        handlers=[console, logging.StreamHandler(os.fdopen(fd, "w"))])
    since = int(time.time())
    results = []
    try:
        log("Log – %s", path)
        log("Kernel %s, desktop %s", os.uname().release, os.getenv("XDG_CURRENT_DESKTOP", "unknown"))
        if Path("/usr/bin/pacman").exists():
            versions = subprocess.run(["pacman", "-Q", "libfprint-goodix55a4", "fprintd"],
                                      capture_output=True, text=True, timeout=10)
            log("%s", versions.stdout.strip() or "Package versions unavailable")
        if args.check:
            with claimed_reader() as dev:
                log("Enrolled – %s", ", ".join(dev.ListEnrolledFingers("(s)", "")))
            return 0
        qualify(results, follow_up=args.follow_up)
    except (KeyboardInterrupt, EOFError, GLib.Error, RuntimeError, OSError, subprocess.TimeoutExpired) as exc:
        log("Incomplete run – %s", str(exc) or "interrupted")
        return 2
    finally:
        if not args.check:
            for label, mark, outcome in results:
                log("%-24s %-9s %s", label, mark, outcome)
            diagnostics(since)
            log("Private log – %s", path)
    return int(any(mark != "PASS" for _, mark, _ in results))


if __name__ == "__main__":
    sys.exit(main())
