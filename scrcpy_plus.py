#!/usr/bin/env python3
"""scrcpy-plus: companion for scrcpy (Windows, no dependencies).

 A. Context-aware key mapping: detects the foreground Android app and swaps key profiles.
 B. Smart clipboard: scrcpy already syncs both ways; this normalizes text (CRLF, Unicode NFC,
    zero-width chars) right before Ctrl+V so Vietnamese/multi-line paste is clean.
 C. Smart typing: Enter / Shift+Enter, Ctrl+Backspace, Ctrl+A.

Usage:  python scrcpy_plus.py [--serial SERIAL] [--no-scrcpy] [-- extra scrcpy args]
Override/extend profiles with scrcpy_plus.json next to this file (same shape as PROFILES).
Keys only act while the scrcpy window is focused. Alt is left alone (scrcpy's own MOD key).
"""
import ctypes, ctypes.wintypes as wt, json, os, queue, re, subprocess, sys, threading, time, unicodedata, argparse

HERE = os.path.dirname(os.path.abspath(__file__))
ADB = os.path.join(HERE, "adb.exe")
SCRCPY = os.path.join(HERE, "scrcpy.exe")
TITLE = "scrcpy-plus"

# Android keycodes: ENTER 66, DEL 67, CTRL_L 113, SHIFT_L 59, A 29, L 40, TAB 61, F5 135
# Actions: key:N | combo:N,N | tap:x,y | swipe:x1,y1,x2,y2,ms (coords = screen fractions) | stick:dir
GLOBAL_RULES = {
    "shift+enter": "combo:59,66",     # newline in chat inputs
    "ctrl+bksp": "combo:113,67",      # delete word
    "ctrl+a": "combo:113,29",         # select all
}
PROFILES = {
    "chat": {
        "packages": ["com.zing.zalo", "com.facebook.orca", "org.telegram.messenger", "com.whatsapp",
                     "com.viber.voip", "com.discord"],
        "rules": {"enter": "key:66"},  # replace with e.g. "tap:0.92,0.93" if an app needs its send button
    },
    "browser": {
        "packages": ["com.android.chrome", "org.mozilla.firefox", "com.microsoft.emmx", "com.brave.browser"],
        "rules": {"ctrl+l": "combo:113,40", "f5": "key:135", "ctrl+tab": "combo:113,61"},
    },
    "video": {  # TikTok & co
        "packages": ["com.zhiliaoapp.musically", "com.ss.android.ugc.trill", "com.google.android.youtube",
                     "com.facebook.katana"],
        "rules": {"space": "tap:0.5,0.5", "down": "swipe:0.5,0.75,0.5,0.25,180", "up": "swipe:0.5,0.25,0.5,0.75,180"},
    },
    "gallery": {
        "packages": ["com.google.android.apps.photos", "com.sec.android.gallery3d", "com.miui.gallery",
                     "com.android.gallery3d", "com.oppo.gallery3d"],
        "rules": {"right": "swipe:0.8,0.5,0.2,0.5,150", "left": "swipe:0.2,0.5,0.8,0.5,150"},
    },
    "game": {  # add your game's package; joystick centre/radius and jump button are screen fractions
        "packages": [],
        "stick": {"cx": 0.17, "cy": 0.72, "r": 0.10},
        "rules": {"w": "stick:up", "s": "stick:down", "a": "stick:left", "d": "stick:right",
                  "space": "tap:0.88,0.70"},
    },
}
cfg_path = os.path.join(HERE, "scrcpy_plus.json")
if os.path.exists(cfg_path):
    with open(cfg_path, encoding="utf-8") as f:
        PROFILES.update(json.load(f))

VK = {"enter": 0x0D, "bksp": 0x08, "space": 0x20, "tab": 0x09, "left": 0x25, "up": 0x26, "right": 0x27,
      "down": 0x28, "f5": 0x74, "esc": 0x1B}
VK.update({chr(c): c for c in range(ord("a"), ord("z") + 1)})
VK_NAME = {v: k for k, v in VK.items()}

def spec_key(vk, ctrl, shift):
    n = VK_NAME.get(vk)
    return None if n is None else ("ctrl+" if ctrl else "") + ("shift+" if shift else "") + n

# ---------- adb ----------
class Adb:
    def __init__(self, serial):
        self.base = [ADB] + (["-s", serial] if serial else [])
        self.q = queue.Queue()
        self.sh = None
        self.size = (1080, 2400)
        self.pkg = ""
        self.stick_keys, self.stick_on = set(), False
        threading.Thread(target=self._worker, daemon=True).start()

    def _open(self):
        self.sh = subprocess.Popen(self.base + ["shell"], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                                   stderr=subprocess.DEVNULL, creationflags=0x08000000)

    def _worker(self):
        while True:
            cmd = self.q.get()
            try:
                if self.sh is None or self.sh.poll() is not None:
                    self._open()
                self.sh.stdin.write((cmd + "\n").encode()); self.sh.stdin.flush()
            except Exception:
                self.sh = None

    def run(self, cmd):
        return subprocess.run(self.base + ["shell", cmd], capture_output=True, text=True, timeout=5,
                              creationflags=0x08000000).stdout

    def send(self, cmd): self.q.put(cmd)

    def poll(self):
        """Foreground package + screen size, ~1/s."""
        try:
            out = self.run("dumpsys window | grep -E 'mCurrentFocus|mFocusedApp'; wm size; "
                           "dumpsys input | grep -m1 SurfaceOrientation")
        except Exception:
            return
        m = re.search(r"mCurrentFocus=Window\{\S+ \S+ ([\w.]+)/", out) or re.search(r"mFocusedApp=.*? ([\w.]+)/", out)
        if m: self.pkg = m.group(1)
        m = re.search(r"(?:Override|Physical) size: (\d+)x(\d+)", out)
        if m:
            w, h = int(m.group(1)), int(m.group(2))
            o = re.search(r"SurfaceOrientation: (\d)", out)
            self.size = (h, w) if o and int(o.group(1)) % 2 else (w, h)

    def px(self, x, y): return int(float(x) * self.size[0]), int(float(y) * self.size[1])

    def do(self, action, prof):
        kind, _, arg = action.partition(":")
        if kind == "key": self.send(f"input keyevent {arg}")
        elif kind == "combo": self.send("input keycombination " + arg.replace(",", " "))
        elif kind == "tap":
            x, y = self.px(*arg.split(",")); self.send(f"input tap {x} {y}")
        elif kind == "swipe":
            a = arg.split(","); x1, y1 = self.px(a[0], a[1]); x2, y2 = self.px(a[2], a[3])
            self.send(f"input swipe {x1} {y1} {x2} {y2} {a[4]}")

    def stick(self, prof, d, down):
        s = prof.get("stick", {"cx": .17, "cy": .72, "r": .1})
        (self.stick_keys.add if down else self.stick_keys.discard)(d)
        dx = ("right" in self.stick_keys) - ("left" in self.stick_keys)
        dy = ("down" in self.stick_keys) - ("up" in self.stick_keys)
        cx, cy = self.px(s["cx"], s["cy"])
        if not (dx or dy):
            if self.stick_on: self.send(f"input motionevent UP {cx} {cy}"); self.stick_on = False
            return
        tx, ty = cx + int(dx * s["r"] * self.size[0]), cy + int(dy * s["r"] * self.size[0])
        if not self.stick_on: self.send(f"input motionevent DOWN {cx} {cy}"); self.stick_on = True
        self.send(f"input motionevent MOVE {tx} {ty}")

# ---------- clipboard (B) ----------
u32 = ctypes.WinDLL("user32", use_last_error=True); k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.GlobalLock.restype = ctypes.c_void_p; k32.GlobalLock.argtypes = [ctypes.c_void_p]
k32.GlobalUnlock.argtypes = [ctypes.c_void_p]; k32.GlobalAlloc.restype = ctypes.c_void_p
k32.GlobalAlloc.argtypes = [wt.UINT, ctypes.c_size_t]
u32.GetClipboardData.restype = ctypes.c_void_p; u32.SetClipboardData.argtypes = [wt.UINT, ctypes.c_void_p]

def clip_get():
    if not u32.OpenClipboard(None): return None
    try:
        h = u32.GetClipboardData(13)
        if not h: return None
        p = k32.GlobalLock(h)
        try: return ctypes.wstring_at(p)
        finally: k32.GlobalUnlock(h)
    finally: u32.CloseClipboard()

def clip_set(text):
    data = (text + "\0").encode("utf-16-le")
    if not u32.OpenClipboard(None): return
    try:
        u32.EmptyClipboard()
        h = k32.GlobalAlloc(0x0002, len(data)); p = k32.GlobalLock(h)
        ctypes.memmove(p, data, len(data)); k32.GlobalUnlock(h)
        u32.SetClipboardData(13, h)
    finally: u32.CloseClipboard()

def normalize(t):
    t = t.replace("\r\n", "\n").replace("\r", "\n").replace(" ", " ")
    t = re.sub("[​‌‍﻿]", "", t)
    return unicodedata.normalize("NFC", t)  # Vietnamese: compose diacritics

def smart_paste():
    t = clip_get()
    if t:
        n = normalize(t)
        if n != t: clip_set(n)

# ---------- keyboard hook ----------
class KBD(ctypes.Structure):
    _fields_ = [("vk", wt.DWORD), ("scan", wt.DWORD), ("flags", wt.DWORD), ("time", wt.DWORD), ("extra", ctypes.c_size_t)]
LRESULT = ctypes.c_ssize_t
HOOKPROC = ctypes.WINFUNCTYPE(LRESULT, ctypes.c_int, wt.WPARAM, wt.LPARAM)
u32.SetWindowsHookExW.argtypes = [ctypes.c_int, HOOKPROC, wt.HINSTANCE, wt.DWORD]; u32.SetWindowsHookExW.restype = wt.HHOOK
u32.CallNextHookEx.argtypes = [wt.HHOOK, ctypes.c_int, wt.WPARAM, wt.LPARAM]; u32.CallNextHookEx.restype = LRESULT
u32.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]

def focused_is_scrcpy():
    buf = ctypes.create_unicode_buffer(64)
    u32.GetWindowTextW(u32.GetForegroundWindow(), buf, 64)
    return buf.value == TITLE

def pressed(vk): return bool(u32.GetAsyncKeyState(vk) & 0x8000)

def profile_for(pkg):
    for name, p in PROFILES.items():
        if pkg in p.get("packages", []): return p
    return None

def main():
    ap = argparse.ArgumentParser(); ap.add_argument("--serial"); ap.add_argument("--no-scrcpy", action="store_true")
    ap.add_argument("rest", nargs="*"); a = ap.parse_args()
    adb = Adb(a.serial)
    proc = None
    if not a.no_scrcpy:
        cmd = [SCRCPY, f"--window-title={TITLE}"] + (["-s", a.serial] if a.serial else []) + a.rest
        proc = subprocess.Popen(cmd)

    def poller():
        while True:
            adb.poll(); time.sleep(1)
            if proc and proc.poll() is not None: os._exit(0)
    threading.Thread(target=poller, daemon=True).start()
    held = {}  # vk -> action kind (to swallow key-up of handled keys)

    @HOOKPROC
    def hook(n, wp, lp):
        if n == 0 and focused_is_scrcpy():
            k = ctypes.cast(lp, ctypes.POINTER(KBD)).contents
            down = wp in (0x100, 0x104)
            if not (k.flags & 0x10) and not pressed(0x12):  # ignore injected keys and Alt combos
                vk = k.vk
                if not down and vk in held:
                    prof, act = held.pop(vk)
                    if act.startswith("stick:"): adb.stick(prof, act[6:], False)
                    return 1
                if down:
                    ctrl, shift = pressed(0x11), pressed(0x10)
                    if ctrl and vk == 0x56: smart_paste(); return u32.CallNextHookEx(None, n, wp, lp)
                    key = spec_key(vk, ctrl, shift)
                    prof = profile_for(adb.pkg)
                    act = key and ((prof or {}).get("rules", {}).get(key) or GLOBAL_RULES.get(key))
                    if act:
                        if vk in held:
                            return 1  # auto-repeat of a handled key
                        if act.startswith("stick:"): adb.stick(prof, act[6:], True)
                        else:
                            adb.do(act, prof)
                            if not act.startswith(("tap", "swipe")) and vk in (0x08,):
                                pass  # backspace-style keys may repeat: allow
                        held[vk] = (prof, act)
                        if vk == 0x08: held.pop(vk)  # let Ctrl+Backspace auto-repeat
                        return 1
        return u32.CallNextHookEx(None, n, wp, lp)

    h = u32.SetWindowsHookExW(13, hook, None, 0)
    if not h: sys.exit("hook failed")
    print("scrcpy-plus running. Ctrl+C here to quit.")
    msg = wt.MSG()
    while u32.GetMessageW(ctypes.byref(msg), None, 0, 0) > 0:
        u32.TranslateMessage(ctypes.byref(msg)); u32.DispatchMessageW(ctypes.byref(msg))

if __name__ == "__main__":
    main()
