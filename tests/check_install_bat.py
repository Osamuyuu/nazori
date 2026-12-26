"""Checks of the Windows installer / uninstaller scripts (packaging/windows), run on copies that install into a
temporary folder: nothing is written to Program Files and nothing asks for administrator rights.

usage: python tests/check_install_bat.py [<folder with the two .bat files>]
exit code 0 = every check passes

The copies differ from the real scripts in three lines only: the destination (a temp folder), the
"am I administrator" test (replaced by a command with a fixed answer; left as it is when this already runs
as administrator), and the line that restarts the script with administrator rights (replaced by a marker
file, so the test can see whether that line was reached; what the folder checks do with it is told there).
"""
import contextlib
import ctypes
import os
import re
import shutil
import subprocess
import sys
import tempfile
import winreg

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(HERE, "..", "packaging", "windows")
fails = 0


def check(what, ok, detail=""):
    global fails
    fails += 0 if ok else 1
    print(f"[{'OK  ' if ok else 'FAIL'}] {what}" + (f"  ({detail})" if detail else ""), flush=True)


def script_name(kind):
    """The installer (kind 0) or uninstaller (kind 1): told apart by content, the file names are not ASCII."""
    for name in sorted(os.listdir(SRC)):
        if name.lower().endswith(".bat") and (b"xcopy" in open(os.path.join(SRC, name), "rb").read()) == (kind == 0):
            return name
    raise RuntimeError("script not found in " + SRC)


def script(kind):
    return open(os.path.join(SRC, script_name(kind)), "rb").read().decode("ascii")


IS_ADMIN = subprocess.run("fltmc", shell=True, capture_output=True).returncode == 0


def make(work, text, admin):
    """A copy of the script that installs into work/dst. admin: True / False = the answer its administrator
    test gets, None = keep the real test."""
    dst = os.path.join(work, "dst", "Nazori.vst3")
    marker = os.path.join(work, "relaunched.txt")
    out, n_dst, n_admin, n_ps = [], 0, 0, 0
    for line in text.splitlines():
        if line.startswith('set "DST='):
            line, n_dst = f'set "DST={dst}"', n_dst + 1
        elif re.match(r"(net session|fltmc)\b", line):
            n_admin += 1
            if admin is not None:
                line = "ver >nul" if admin else "cmd /c exit 1"
        elif line.startswith("powershell ") or line.strip().startswith("powershell "):
            line, n_ps = line[:len(line) - len(line.lstrip())] + f'echo relaunch>>"{marker}" & ver >nul', n_ps + 1
        out.append(line)
    assert (n_dst, n_admin, n_ps) == (1, 1, 1), (n_dst, n_admin, n_ps)
    path = os.path.join(work, "run.bat")
    open(path, "w", newline="").write("\r\n".join(out) + "\r\n")
    return path, dst, marker


def run(path, arg):
    r = subprocess.run(["cmd", "/c", path, arg], capture_output=True, text=True, stdin=subprocess.DEVNULL, timeout=120)
    return r.stdout + r.stderr


def bundle(folder, content, version):
    for rel, data in ((dll, content), (info, version)):
        os.makedirs(os.path.dirname(os.path.join(folder, rel)), exist_ok=True)
        open(os.path.join(folder, rel), "wb").write(data)


def payload(work, content):
    bundle(os.path.join(work, "Nazori.vst3"), content, b"new version")


def installed(dst, layout, content=None):
    """What is there before the script runs: "folder" (the bundle, an older version), "file" (one file of that
    name, from another way of installing) or "empty" (a folder with nothing in it). Returns the plug-in file."""
    if os.path.isdir(dst):
        shutil.rmtree(dst)
    elif os.path.exists(dst):
        os.remove(dst)
    if layout == "empty":
        os.makedirs(dst)
        return None
    if layout == "folder":
        bundle(dst, content or OLD, b"old version")
        return os.path.join(dst, dll)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    open(dst, "wb").write(content or OLD)
    return dst


def state(dst):
    """Everything at the destination: None, the bytes of one file, or {path in the folder: bytes}."""
    if os.path.isfile(dst):
        return open(dst, "rb").read()
    if not os.path.exists(dst):
        return None
    return {os.path.relpath(os.path.join(d, n), dst): open(os.path.join(d, n), "rb").read() for d, _, names in os.walk(dst) for n in names}


class Loaded:
    """The file loaded as a module by a second process: exactly the hold a host has on a plug-in."""
    def __init__(self, path):
        code = "import ctypes, sys; h = ctypes.WinDLL(sys.argv[1]); print('loaded', flush=True); sys.stdin.readline()"
        self.p = subprocess.Popen([sys.executable, "-c", code, path], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        assert self.p.stdout.readline().strip() == "loaded", path

    def release(self):
        self.p.communicate("\n", timeout=60)


def lock(path):
    """Hold the file the way a host holds a loaded plug-in: others may read it, not write or delete it."""
    k = ctypes.windll.kernel32
    k.CreateFileW.restype = ctypes.c_void_p
    h = k.CreateFileW(path, 0x80000000, 0x1, None, 3, 0, None)   # GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING
    assert h not in (None, ctypes.c_void_p(-1).value), "could not lock " + path
    return h


def unlock(h):
    ctypes.windll.kernel32.CloseHandle(ctypes.c_void_p(h))


NEW, OLD = b"new plug-in " * 1000, b"old plug-in " * 700
dll = os.path.join("Contents", "x86_64-win", "Nazori.vst3")
info = os.path.join("Contents", "Resources", "moduleinfo.json")
new_state, old_state = {dll: NEW, info: b"new version"}, {dll: OLD, info: b"old version"}
ADVICE = "simple place such as C:\\Nazori and run it again"
admin = None if IS_ADMIN else True
print("running as administrator: " + ("yes (the real administrator test is used)" if IS_ADMIN else "no (the test is answered 'yes')"))

with tempfile.TemporaryDirectory(prefix="nazori_bat_") as work:
    payload(work, NEW)
    bat, dst, marker = make(work, script(0), admin)

    out = run(bat, "/nopause")
    check("install into an empty folder: [OK] and the file is in place", "[OK] Installed" in out
          and open(os.path.join(dst, dll), "rb").read() == NEW, out.strip().splitlines()[-1] if out.strip() else "no output")

    # an older version is installed and a host has it loaded
    open(os.path.join(dst, dll), "wb").write(OLD)
    h = lock(os.path.join(dst, dll))
    out = run(bat, "/nopause")
    unlock(h)
    still_old = open(os.path.join(dst, dll), "rb").read() == OLD
    check("plug-in in use (file locked): the old file is still there ...", still_old)
    check("... and the installer says so instead of [OK]", "[OK]" not in out and "[FAIL]" in out and "in use" in out and ADVICE not in out,
          " / ".join(l.strip() for l in out.strip().splitlines()[-2:]))
    out = run(bat, "/nopause")
    check("after the host is closed the same installer replaces it", "[OK] Installed" in out and open(os.path.join(dst, dll), "rb").read() == NEW)

    # the copy started with administrator rights ("/elevated") must never ask for them again,
    # also where the administrator test cannot succeed
    bat, dst, marker = make(work, script(0), False)
    shutil.rmtree(os.path.join(work, "dst"))
    out = run(bat, "/elevated")
    check("installer /elevated with a failing administrator test: no second request", not os.path.exists(marker))
    check("  ... and it did the copying", os.path.exists(os.path.join(dst, dll)))
    if os.path.exists(marker):
        os.remove(marker)
    if not os.path.exists(os.path.join(dst, dll)):
        shutil.copytree(os.path.join(work, "Nazori.vst3"), dst)
    out = run(bat, "/nopause")
    check("installer without rights: asks once, then verifies", os.path.exists(marker) and open(marker).read().count("relaunch") == 1
          and "[OK] Installed" in out)
    os.remove(marker)

    # the restarted copy did nothing (it does not see the user's network drives, for example): say what to do, not only "in use"
    open(os.path.join(dst, dll), "wb").write(OLD)
    out = run(bat, "/nopause")
    check("installer: the administrator step changed nothing: [FAIL] and what to do about the folder", "[FAIL]" in out and "[OK]" not in out
          and ADVICE in out, out.strip().splitlines()[-1] if out.strip() else "no output")
    shutil.rmtree(dst)
    out = run(bat, "/nopause")
    check("  ... the same on a first install", "[FAIL] Not found" in out and ADVICE in out)
    shutil.copytree(os.path.join(work, "Nazori.vst3"), dst)
    ubat, dst, marker = make(work, script(1), False)
    out = run(ubat, "/nopause")
    check("  ... the same for the uninstaller", "[FAIL]" in out and "[OK]" not in out and ADVICE in out and os.path.exists(dst))
    os.remove(marker)

    ubat, dst, marker = make(work, script(1), False)
    check("  (installed before the uninstaller runs)", os.path.exists(os.path.join(dst, dll)))
    out = run(ubat, "/elevated")
    check("uninstaller /elevated with a failing administrator test: no second request", not os.path.exists(marker))
    check("  ... and it removed the plug-in", not os.path.exists(dst))

    ubat, dst, marker = make(work, script(1), admin)
    out = run(ubat, "/nopause")
    check("uninstaller with nothing installed says so", "Not installed" in out, out.strip())
    bat, dst, marker = make(work, script(0), admin)
    run(bat, "/nopause")
    ubat, dst, marker = make(work, script(1), admin)
    h = lock(os.path.join(dst, dll))
    out = run(ubat, "/nopause")
    unlock(h)
    check("uninstall while the plug-in is in use: reported as not removed", "[FAIL]" in out and "[OK]" not in out, out.strip().splitlines()[0] if out.strip() else "")
    out = run(ubat, "/nopause")
    check("uninstall: [OK] and the folder is gone", "[OK] Removed" in out and not os.path.exists(dst))

# The plug-in in use, and the two layouts an earlier install can have left. Nothing may be touched while a program
# has the plug-in loaded: the rest of the folder (moduleinfo.json) used to be replaced around the old plug-in file.
def last(text):
    return " / ".join(l.strip() for l in text.strip().splitlines()[-2:])


with tempfile.TemporaryDirectory(prefix="nazori_bat_") as work:
    system = os.path.join(os.environ["SystemRoot"], "System32")
    real_old = open(os.path.join(system, "version.dll"), "rb").read()   # a real DLL, so that a process can load it
    payload(work, NEW)
    holds = (("open in another program", None, lambda f: (lambda h: lambda: unlock(h))(lock(f))),
             ("loaded as a module", real_old, lambda f: Loaded(f).release))
    for layout, name in (("folder", "the bundle folder"), ("file", "one file")):
        for how, content, hold in holds:
            for kind, what in ((0, "installer"), (1, "uninstaller")):
                bat, dst, marker = make(work, script(kind), admin)
                f = installed(dst, layout, content)
                before = state(dst)
                release = hold(f)
                try:
                    out = run(bat, "/nopause")
                    kept = state(dst) == before
                    quiet = run(bat, "/elevated")
                    kept_too = state(dst) == before
                finally:
                    release()
                reason = "in use" if kind == 0 else "Could not remove"
                check(f"{what}, {name} {how}: [FAIL], \"{reason}\"", "[FAIL]" in out and "[OK]" not in out and reason in out, last(out))
                check("  ... and nothing at the destination was touched", kept)
                check("  ... nor by the copy with administrator rights, which prints nothing and asks for nothing",
                      kept_too and quiet == "" and not os.path.exists(marker), quiet.strip())
                out = run(bat, "/nopause")
                check("  ... released, the same script does its work",
                      ("[OK] Installed" in out and state(dst) == new_state) if kind == 0 else ("[OK] Removed" in out and state(dst) is None), last(out))
    # a plug-in file copied there by hand can be read-only: that is not "in use"
    for layout, name in (("folder", "the bundle folder"), ("file", "one file")):
        for kind, what in ((0, "installer"), (1, "uninstaller")):
            bat, dst, marker = make(work, script(kind), admin)
            f = installed(dst, layout)
            os.chmod(f, 0o444)
            out = run(bat, "/nopause")
            if os.path.exists(f):
                os.chmod(f, 0o666)
            check(f"{what}, {name} read-only: the script does its work",
                  ("[OK] Installed" in out and state(dst) == new_state) if kind == 0 else ("[OK] Removed" in out and state(dst) is None), last(out))
    for layout, name in (("file", "one file"), ("empty", "an empty folder")):
        bat, dst, marker = make(work, script(0), admin)
        installed(dst, layout)
        out = run(bat, "/nopause")
        check(f"installer over {name}: [OK], the bundle folder with the new files", "[OK] Installed" in out and state(dst) == new_state, last(out))
        bat, dst, marker = make(work, script(1), admin)
        installed(dst, layout)
        out = run(bat, "/nopause")
        check(f"uninstaller on {name}: [OK] Removed, nothing left", "[OK] Removed" in out and state(dst) is None, last(out))

# The folder the scripts lie in. Windows starts a .bat as administrator with a command line from the registry,
# cmd.exe /C "<path>" /elevated, and cmd takes those quotes off again when the path has no blank in it or has one of cmd's
# special characters: from some folders the copy with administrator rights never starts (what is left of the path could even
# be another program). The scripts must know exactly those folders before they ask. Nobody is asked for rights here: the
# scripts' own PowerShell line runs with a function in place of Start-Process that writes down what it is given, and then
# the registry's command line runs as it is, without the rights.
with winreg.OpenKey(winreg.HKEY_CLASSES_ROOT, r"batfile\shell\runas\command") as key:
    RUNAS = winreg.QueryValueEx(key, "")[0]
ASK = 'powershell -NoProfile -Command "try {'
NOTE = ("function Start-Process { param($FilePath, $ArgumentList, $Verb, [switch]$Wait, $ErrorAction)"
        " [IO.File]::WriteAllText($env:TEST_GIVEN, $FilePath + '|' + $ArgumentList + '|' + $Verb + '|' + $Wait) } ")


def far(path):
    """The spelling with which Python itself can use a path of 260 characters and more."""
    return path if path.startswith("\\\\") else "\\\\?\\" + path


def plain(text):
    """ASCII only, one ? for any other letters: the console's code page need not have them all."""
    return re.sub(r"\?+", "?", text.encode("ascii", "replace").decode())


def call(line, folder, **env):
    r = subprocess.run(line, capture_output=True, text=True, errors="replace", stdin=subprocess.DEVNULL, timeout=120, cwd=folder,
                       env=dict(os.environ, **env), creationflags=subprocess.CREATE_NO_WINDOW)
    return r.stdout, r.stderr.strip()


def in_folder(folder, kind, work, rights=False, quick=False):
    """Puts a copy of the script and a new plug-in into the folder and starts it there as a double click does ("<path>"),
    with an older version installed. quick: without the PowerShell. Returns: would Windows start this path as administrator
    (tried on a stub), what the script said, the error text, what Start-Process was given (None: not reached), what is
    installed afterwards."""
    bat, given, mark = os.path.join(folder, script_name(kind)), os.path.join(work, "given.txt"), os.path.join(work, "started.txt")
    dst = os.path.join(work, "dst", "Nazori.vst3")
    for f in (given, mark):
        if os.path.exists(f):
            os.remove(f)
    os.makedirs(far(folder), exist_ok=True)
    payload(far(folder), NEW)
    installed(dst, "folder")
    here = work if len(bat) > 200 else folder

    open(far(bat), "wb").write(b'@echo off\r\nif /i "%~1"=="/elevated" >"%TEST_STARTED%" echo yes\r\n')
    call(RUNAS.replace("%SystemRoot%", os.environ["SystemRoot"]).replace("%1", bat).replace("%*", "/elevated"), here, TEST_STARTED=mark)

    out = []
    for line in script(kind).splitlines():
        if line.startswith('set "DST='):
            line = f'set "DST={dst}"'
        elif re.match(r"(net session|fltmc)\b", line):
            line = "ver >nul" if rights else "cmd /c exit 1"
        elif line.strip().startswith(ASK):
            out.append('echo asked>"%TEST_GIVEN%" & ver >nul' if quick else line.replace("try {", NOTE + "try {", 1))
            line = "if not errorlevel 1 (" + RUNAS.replace("%1", "%~f0").replace("%*", "/elevated") + " & ver >nul)"
        out.append(line)
    open(far(bat), "wb").write(("\r\n".join(out) + "\r\n").encode("ascii"))
    said, err = call(f'"{bat}" /nopause', here, TEST_GIVEN=given)
    return (os.path.exists(mark), said, err, open(given, encoding="utf-8").read() if os.path.exists(given) else None, state(dst))


def judge(folder, kind, result, quick=False):
    """What is wrong with that. Where Windows can start the script as administrator it asks, hands over its own path and the
    work gets done; where Windows cannot, it says so before it asks, says what to do, and nothing is touched."""
    starts, said, err, given, after = result
    bat = os.path.join(folder, script_name(kind))
    if starts:
        done = ("[OK] Installed" in said and after == new_state) if kind == 0 else ("[OK] Removed" in said and after is None)
        right = given is not None if quick else given is not None and os.path.normcase(given) == os.path.normcase(bat + "|/elevated|RunAs|True")
        wrong = [t for t, bad in (("the work is not done", not done), (f"Start-Process was given: {given}", not right)) if bad]
    else:
        told = "[FAIL]" in said and "cannot start this file as administrator" in said and ADVICE in said and f'"{plain(bat)}"' in plain(said)
        wrong = [t for t, bad in (("asked all the same", given is not None or "Asking" in said), ("the reason and what to do are not said", not told),
                                  ("the destination was touched", after != old_state)) if bad]
    return wrong + (["error text: " + err.splitlines()[0]] if err else [])


def tell(wrong, said):
    return "; ".join(wrong) + ("  ->  " + plain(last(said)) if wrong else "")


@contextlib.contextmanager
def drive_letter(folder):
    """The folder as the root of a drive, for a moment (as "subst" does it, without a message to the desktop).
    One test at a time: two that run side by side can take the same letter."""
    k = ctypes.windll.kernel32
    k.CreateMutexW.restype = ctypes.c_void_p
    turn = ctypes.c_void_p(k.CreateMutexW(None, False, "check_install_bat.py drive letter"))
    k.WaitForSingleObject(turn, 120000)
    try:
        used = k.GetLogicalDrives()
        letter = next(c for c in "BQRSTUVWXYZP" if not used >> (ord(c) - 65) & 1) + ":"
        assert k.DefineDosDeviceW(0x8, letter, folder), "no drive letter"             # DDD_NO_BROADCAST_SYSTEM
        try:
            yield letter + "\\"
        finally:
            k.DefineDosDeviceW(0x8 | 0x2 | 0x4, letter, folder)                       # ... REMOVE_DEFINITION, EXACT_MATCH_ON_REMOVE
    finally:
        k.ReleaseMutex(turn)
        k.CloseHandle(turn)


# (the name of the folder, does Windows start a .bat from there as administrator)
FOLDERS = (("Nazori-windows", True), ("Nazori windows", True), ("Nazori-windows (1)", True), ("Nazori-windows(1)", False), ("Nazori,1.2", False),
           ("R&D", False), ("mix & master", False), ("a^b", False), ("me @ home", False), ("me@home", True), ("(a) & b, c@d", False),
           ("it's", True), ("it\u2019s here", True), ("100%", True), ("50%off (1)", True), ("a %b% c", True), ("hey! !a!", True), ("[x] {y}", True),
           ("$a `b +-~#._", True), ("\ud55c\uae00 \ud3f4\ub354", True), ("\ud55c\uae00(1)", False), ("caf\u00e9", True))
SCRIPTS = ((0, "installer"), (1, "uninstaller"))

with tempfile.TemporaryDirectory(prefix="nazori_bat_", dir=far(tempfile.gettempdir())) as far_work:
    work = os.path.realpath(far_work[4:])   # (without the short 8.3 names a temp folder can have)
    simple = not set(work) & set(" &^(),;=@")
    for name, starts in FOLDERS:
        for kind, what in SCRIPTS:
            folder = os.path.join(work, "names", name)
            result = in_folder(folder, kind, work)
            wrong = judge(folder, kind, result)
            if simple and result[0] != starts:
                wrong.append("unexpected: Windows " + ("starts" if result[0] else "does not start") + " it from here")
            check(f"{what} in \"{plain(name)}\": " + ("asks and does its work" if starts else "says that Windows cannot start it there, before it asks"),
                  not wrong, tell(wrong, result[1]))

    # every other character a name can have, alone and with a blank: the scripts know what Windows does with it
    for kind, what in SCRIPTS:
        wrong = []
        for c in map(chr, range(33, 127)):
            if not c.isalnum() and c not in '<>:"/\\|?*':
                for name in (f"x{c}y", f"x {c}y"):
                    folder = os.path.join(work, "all", name)
                    wrong += [name] if judge(folder, kind, in_folder(folder, kind, work, quick=True), True) else []
        check(f"{what}: right in folders with any ASCII sign in their name, without and with a blank", not wrong, " ".join(f'"{n}"' for n in wrong))

    for kind, what in SCRIPTS:
        for name in ("R&D", "Nazori-windows(1)"):
            starts, said, err, given, after = in_folder(os.path.join(work, "names", name), kind, work, rights=True)
            check(f"{what} in \"{name}\", with administrator rights already: nothing to ask or to say, does its work",
                  given is None and not err and "[FAIL]" not in said and (("[OK] Installed" in said and after == new_state) if kind == 0
                  else ("[OK] Removed" in said and after is None)), plain(last(said)))

    for kind, what in SCRIPTS:
        with drive_letter(work) as root:
            result = in_folder(root, kind, work)
            wrong = judge(root, kind, result)
        check(f"{what} in the root of a drive: asks and does its work", not wrong, tell(wrong, result[1]))

    share = "\\\\localhost\\" + work[0] + "$" + work[2:]
    for name in ("net", "net R&D") if os.path.isdir(share) else ():
        for kind, what in SCRIPTS:
            folder = os.path.join(share, name)
            result = in_folder(folder, kind, work)
            wrong = [w for w in judge(folder, kind, result) if not w.startswith("error text")]   # (cmd remarks on such a folder)
            check(f"{what} in a network folder \"{name}\": " + ("says that Windows cannot start it there" if "&" in name else "asks and does its work"),
                  not wrong, tell(wrong, result[1]))
    if not os.path.isdir(share):
        print("[ -- ] network folder: not tried, this machine's own share cannot be opened")

    # xcopy passes over files whose path has 260 characters or more: the path of the folder Nazori.vst3 may have 224 at most
    for length, fits in ((224, True), (225, False), (240, False)):
        for kind, what in SCRIPTS:
            folder, goal = os.path.join(work, "long"), length - len("\\Nazori.vst3")
            while goal - len(folder) > 60:
                folder += "\\" + "p" * 40
            folder += "\\" + "p" * (goal - len(folder) - 1)
            result = in_folder(folder, kind, work)
            if fits or kind == 1:
                wrong = judge(folder, kind, result)
                check(f"{what}, the path of the new Nazori.vst3 has {length} characters: asks and does its work", not wrong, tell(wrong, result[1]))
            else:
                starts, said, err, given, after = result
                check(f"{what}, the path of the new Nazori.vst3 has {length} characters: too long to copy from, says so before anything is touched",
                      "[FAIL]" in said and "too long" in said and ADVICE in said and given is None and after == old_state and not err, plain(last(said)))

# Guards: how rights are asked for cannot be tested here (it takes a real Windows prompt), so these lines may only
# change together with a test by hand.
RELAUNCH = ("powershell -NoProfile -Command \"try { Start-Process -FilePath $env:NAZORI_SELF -ArgumentList '/elevated' -Verb RunAs -Wait"
            " -ErrorAction Stop } catch { Write-Host ('  reason: ' + $_.Exception.Message); exit 1 }\"")
for name in sorted(os.listdir(SRC)):
    if name.lower().endswith(".bat"):
        raw = open(os.path.join(SRC, name), "rb").read()
        lines = raw.decode("ascii", "replace").splitlines()
        what = "installer" if b"xcopy" in raw else "uninstaller"
        check(f"{what}: plain ASCII, every line ends in CR LF", max(raw) < 128 and raw.count(b"\n") == raw.count(b"\r\n") == raw.count(b"\r"))
        check(f"{what}: the lines that test for and ask for administrator rights are the tried ones",
              lines.count("fltmc >nul 2>&1") == 1 and lines.count(RELAUNCH) == 1 and lines.count('set "NAZORI_SELF=%~f0"') == 1)

print("ALL OK" if fails == 0 else f"{fails} FAILED")
sys.exit(1 if fails else 0)
