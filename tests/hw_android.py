"""The Android app on a real QMX, driven over adb. Receive only: it NEVER transmits.

    python3 tests/hw_android.py [screenshot directory]

Needs adb on the PATH with one device connected over Wi-Fi (the device's USB
port holds the radio), the app installed on it and already allowed to use the
QMX, and the screen on and unlocked. Leave the device alone while it runs:
a touch changes what the checks read.

It starts the app afresh, reads the screen's text with uiautomator and taps
keys by their label, so it works with the device upright or on its side. It
checks that the app finds the radio and reads it over CAT, the SPLIT, band
and mode keys, a hardware keyboard's arrows, Enter and Space, a band the
radio refuses, and that the link and the audio hold for 30 s; then it prints
the CPU use and the frame timing.

Written against a QMX for 20 to 10 m: it expects 20 and 17 m to work and 40
and 80 m to be refused. The radio is left on the frequency and mode it
started on, with SPLIT off; the band keys it found refused stay off until
the app connects again.
"""
import re, subprocess, sys, time

PKG = "io.github.rigface"
results = []


def adb(*a, timeout=40):
    return subprocess.run(["adb", *a], capture_output=True, text=True, timeout=timeout).stdout


def screen():
    """[(text, x, y, height)] of what is on the screen, in the order it is laid out; x, y are centres."""
    for _ in range(3):
        adb("shell", "uiautomator", "dump", "/sdcard/ui.xml")
        xml = adb("shell", "cat", "/sdcard/ui.xml")
        out = []
        for m in re.finditer(r'text="([^"]+)"[^>]*bounds="\[(\d+),(\d+)\]\[(\d+),(\d+)\]"', xml):
            t, x0, y0, x1, y1 = m.group(1), *map(int, m.groups()[1:])
            out.append((t, (x0 + x1) // 2, (y0 + y1) // 2, y1 - y0))
        if out:
            return out
        time.sleep(0.5)
    return []


def state():
    # found by what they are, not where: the panel lays out differently upright and on its side
    s = screen()
    names = [t for t, *_ in s]
    digits = sorted((x, t) for t, x, y, h in s if re.fullmatch(r"\d", t) and h > 100)
    after = lambda label: names[names.index(label) + 1] if label in names[:-1] else ""
    return {
        "hz": int("".join(t for _, t in digits)) if digits else None,
        "header": after("RIGFACE"),
        "other": next((t for t in names if re.search(r"^(TX )?[AB]  [\d.]+  \w+$", t)), ""),
        "mode": after("RX") or after("TX"),
    }


def tap(label, *_):
    # the keys' labels are the taller ones; the badges along the top are shorter
    hit = [(x, y) for t, x, y, h in screen() if t == label and 40 <= h <= 100]
    if not hit:
        raise RuntimeError("no key " + label)
    adb("shell", "input", "tap", str(hit[0][0]), str(hit[0][1]))


def shot(name):
    """A screenshot, if a directory for them was given."""
    if len(sys.argv) > 1:
        with open(f"{sys.argv[1]}/hw-android-{name}.png", "wb") as f:
            f.write(subprocess.run(["adb", "exec-out", "screencap", "-p"], capture_output=True, timeout=40).stdout)


def check(name, ok, detail=""):
    results.append((name, ok, detail))
    print(("PASS  " if ok else "FAIL  ") + name + ("   " + detail if detail else ""), flush=True)


def wait_for(pred, secs=6):
    end = time.time() + secs
    st = state()
    while not pred(st) and time.time() < end:
        time.sleep(0.4)
        st = state()
    return st


def app_log(pid):
    return [l for l in adb("logcat", "-d").splitlines() if f" {pid} " in l]


# ---- 1. a fresh start finds and opens the radio by itself
adb("logcat", "-c")
adb("shell", "am", "start", "-S", "-n", PKG + "/.MainActivity")
st = wait_for(lambda s: "QMX" in s["header"], 12)
check("connects on launch", "QMX" in st["header"] and "usb" in st["header"], st["header"])
check("firmware version read over CAT", bool(re.search(r"fw \d+\.\d+", st["header"])), st["header"])
check("frequency read over CAT", bool(st["hz"]) and 1_000_000 < st["hz"] < 60_000_000, str(st["hz"]))
if not (st["hz"] and "QMX" in st["header"]):
    # no keys or taps at whatever is on the screen instead
    sys.exit("No radio on the panel: is the device awake and unlocked, with the QMX plugged in and allowed?")
pid = adb("shell", "pidof", PKG).strip()
start_hz, start_mode = st["hz"], st["mode"]
print(f"      start: {start_hz} Hz {start_mode}, other VFO '{st['other']}'")

# ---- 2. SPLIT off (so nothing can key on another band), and that the key works
if st["other"].startswith("TX "):
    tap("SPLIT")
    st = wait_for(lambda s: not s["other"].startswith("TX "))
    check("SPLIT key turns split off", not st["other"].startswith("TX "), st["other"])
else:
    check("split is off at start", True, st["other"])

# ---- 3. tuning: one step up and back with the arrow keys
before = state()["hz"]
seen = [before]
for k in ["RIGHT", "RIGHT", "LEFT", "LEFT", "UP", "DOWN"]:
    adb("shell", "input", "keyevent", "KEYCODE_DPAD_" + k)
    seen.append(wait_for(lambda s: s["hz"] != seen[-1], 2)["hz"])
check("every arrow key tunes (right right left left up down)", all(a != b for a, b in zip(seen, seen[1:])) and seen[-1] == seen[0],
      " ".join(str(x) for x in seen))
for k in ["TAB", "TAB", "ENTER", "SPACE"]:
    adb("shell", "input", "keyevent", "KEYCODE_" + k)
time.sleep(1)
names = [t for t, *_ in screen()]
check("Enter and Space press no key on the screen", "Done" not in names and "CANCEL" not in names and state()["hz"] == seen[-1])
before = state()["hz"]

# ---- 4. band change and return; hold each for 4 s so a radio that refused would have pulled the readout back
start_band = next((b for b, lo, hi in [("160", 1.8e6, 2e6), ("80", 3.5e6, 4e6), ("60", 5.2e6, 5.5e6), ("40", 7e6, 7.3e6),
                                       ("30", 10.1e6, 10.15e6), ("20", 14e6, 14.35e6), ("17", 18.068e6, 18.168e6),
                                       ("15", 21e6, 21.45e6), ("12", 24.89e6, 24.99e6), ("10", 28e6, 29.7e6)]
                   if lo <= before <= hi), "20")
other_band, lo, hi = ("17", 18.068e6, 18.168e6) if start_band != "17" else ("20", 14e6, 14.35e6)
tap(other_band, 1300, 1560)
st = wait_for(lambda s: s["hz"] and lo <= s["hz"] <= hi)
time.sleep(4)
st = state()
check(f"band key {other_band} m moves the radio and it stays there", bool(st["hz"]) and lo <= st["hz"] <= hi, f"{st['hz']} {st['mode']}")
shot(f"band-{other_band}m")
tap(start_band, 1300, 1560)
st = wait_for(lambda s: s["hz"] and abs(s["hz"] - before) < 1e6)
check(f"band key {start_band} m returns", bool(st["hz"]) and abs(st["hz"] - before) < 1e6, f"{st['hz']} {st['mode']}")

# ---- 4b. a band this radio does not cover (a QMX for 20 to 10 m): nothing moves, the key goes off
tap("40")
time.sleep(4)
st = state()
check("a band the radio refuses leaves frequency and mode alone", st["hz"] == before and st["mode"] == start_mode, f"{st['hz']} {st['mode']}")
try:
    tap("80"); time.sleep(1.2)
    said = state()["header"]
    time.sleep(3)
    st = state()
    check("and says so", "does not cover" in said, said)
    check("again for 80 m", st["hz"] == before and st["mode"] == start_mode, f"{st['hz']} {st['mode']}")
except RuntimeError as e:
    check("refused band test ran", False, str(e))

# ---- 5. mode: CW and back
tap("CW", 1560, 1660)
st = wait_for(lambda s: s["mode"].startswith("CW"))
time.sleep(2)
st = state()
check("mode key CW", st["mode"].startswith("CW"), st["mode"])
tap(start_mode, 1560, 1760)
st = wait_for(lambda s: s["mode"] == start_mode)
check(f"mode back to {start_mode}", st["mode"] == start_mode, st["mode"])

# ---- 6. put the frequency back exactly, by typing it
if st["hz"] != start_hz:
    for ch in f"{start_hz / 1e6:.6f}":
        adb("shell", "input", "keyevent", "KEYCODE_PERIOD" if ch == "." else "KEYCODE_" + ch)
    adb("shell", "input", "keyevent", "KEYCODE_ENTER")
    st = wait_for(lambda s: s["hz"] == start_hz)
check("frequency restored (typed on the keyboard if it had moved)", st["hz"] == start_hz, f"{st['hz']}")

# ---- 7. leave it alone for 30 s: the link and the audio must hold
adb("logcat", "-c")
time.sleep(30)
log = app_log(pid)
reopened = sum("AAudioStreamBuilder_openStream() returns" in l for l in log)
xruns = sum(bool(re.search(r"xrun|underrun|overrun", l, re.I)) for l in log)
crashes = sum("FATAL" in l or "AndroidRuntime" in l for l in log)
st = state()
check("still connected after 30 s idle", "QMX" in st["header"], st["header"])
check("no audio stream reopened while idle", reopened == 0, f"{reopened} reopen(s)")
check("no audio dropouts logged", xruns == 0, f"{xruns}")
check("no crash", crashes == 0 and adb("shell", "pidof", PKG).strip() == pid)
aa = adb("shell", "dumpsys", "media.aaudio")
check("AAudio reports zero XRuns on its streams", bool(re.findall(r"XRuns = (\d+)", aa)) and all(x == "0" for x in re.findall(r"XRuns = (\d+)", aa)),
      ",".join(re.findall(r"XRuns = (\d+)", aa)))

# ---- measurements, not pass or fail
adb("shell", "dumpsys", "gfxinfo", PKG, "reset")
time.sleep(10)
g = adb("shell", "dumpsys", "gfxinfo", PKG)
top = adb("shell", "top", "-b", "-n", "1", "-d", "3", "-p", pid).strip().splitlines()[-1].split()
print("      cpu %s%%   frames: %s, %s, %s" % (
    top[8] if len(top) > 8 else "?",
    *(re.search(p, g).group(0) if re.search(p, g) else "?" for p in (r"Total frames rendered: \d+", r"Janky frames: \d+ \([\d.]+%\)", r"90th percentile: \d+ms"))))
shot("end")
bad = [n for n, ok, _ in results if not ok]
print(f"\n{len(results) - len(bad)} of {len(results)} passed" + (": failed: " + "; ".join(bad) if bad else ""))
sys.exit(1 if bad else 0)
