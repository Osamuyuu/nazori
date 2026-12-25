"""check_window.py NAZORI.vst3: the plug-in's window as a VST3 host holds it (IPlugView in a window of the host's), Windows only.

Hosts tell the size after they attach the view, or (Studio One, the first time the event changes) before it. The window inside the host's
panel has to have that size in both cases. No sound, no ARA document: the window is the same one."""
import ctypes, ctypes.wintypes as w, sys, time
from pathlib import Path

if sys.platform != "win32":
    print("check_window: Windows only, skipped"); sys.exit(0)
P = ctypes.c_void_p
u, k = ctypes.WinDLL("user32"), ctypes.WinDLL("kernel32")
k.LoadLibraryExW.restype = w.HMODULE; k.LoadLibraryExW.argtypes = [w.LPCWSTR, w.HANDLE, w.DWORD]
k.GetProcAddress.restype = P; k.GetProcAddress.argtypes = [w.HMODULE, ctypes.c_char_p]
u.CreateWindowExW.restype = w.HWND
u.CreateWindowExW.argtypes = [w.DWORD, w.LPCWSTR, w.LPCWSTR, w.DWORD, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, w.HWND, w.HMENU, w.HINSTANCE, P]
u.GetWindow.restype = w.HWND; u.GetWindow.argtypes = [w.HWND, w.UINT]
u.GetClientRect.argtypes = [w.HWND, P]; u.DestroyWindow.argtypes = [w.HWND]; u.DispatchMessageW.argtypes = [P]; u.ShowWindow.argtypes = [w.HWND, ctypes.c_int]
try: ctypes.windll.shcore.SetProcessDpiAwareness(2)
except Exception: pass


def uid(a, b, c, d):                    # INLINE_UID of the SDK on Windows
    return bytes([a & 255, a >> 8 & 255, a >> 16 & 255, a >> 24, b >> 16 & 255, b >> 24, b & 255, b >> 8 & 255]) + c.to_bytes(4, "big") + d.to_bytes(4, "big")


UNKNOWN, FACTORY = uid(0, 0, 0xC0000000, 0x46), uid(0x7A4D811C, 0x52114A1F, 0xAED9D2EE, 0x0B43BF9F)
COMPONENT, CONTROLLER = uid(0xE831FF31, 0xF2D54301, 0x928EBBEE, 0x25697802), uid(0xDCD7BBE3, 0x7742448D, 0xA874AACC, 0x979C759E)
CONNECTION, HOSTAPP = uid(0x70A4156F, 0x6E6E4026, 0x989148BF, 0xAA60D8D1), uid(0x58E595CC, 0xDB2D4969, 0x8B6AAF8C, 0x36A664E5)
FRAME = uid(0x367FAF01, 0xAFA94693, 0x8D4DA2A0, 0xED0882A3)


class Rect(ctypes.Structure): _fields_ = [(n, ctypes.c_int32) for n in ("left", "top", "right", "bottom")]


def call(obj, index, res, *args):       # args: (type, value)
    table = ctypes.cast(ctypes.cast(obj, ctypes.POINTER(P))[0], ctypes.POINTER(P))
    return ctypes.WINFUNCTYPE(res, P, *[t for t, _ in args])(table[index])(obj, *[v for _, v in args])


def query(obj, iid):
    out = P()
    assert call(obj, 0, ctypes.c_int32, (ctypes.c_char_p, iid), (P, ctypes.byref(out))) == 0 and out.value, "interface missing"
    return out.value


keep = []


def host_object(iid, *methods):         # an object of the host's: FUnknown and these methods
    obj = (P * 1)()
    def qi(this, i, out):
        ok = ctypes.string_at(i, 16) in (UNKNOWN, iid)
        ctypes.cast(out, ctypes.POINTER(P))[0] = this if ok else None
        return 0 if ok else -2147467262
    fns = [ctypes.WINFUNCTYPE(ctypes.c_int32, P, P, P)(qi), ctypes.WINFUNCTYPE(ctypes.c_uint32, P)(lambda _: 100), ctypes.WINFUNCTYPE(ctypes.c_uint32, P)(lambda _: 100), *methods]
    table = (P * len(fns))(*[ctypes.cast(f, P) for f in fns]); obj[0] = ctypes.cast(table, P)
    keep.extend([fns, table, obj]); return ctypes.addressof(obj)


def pump(seconds):
    end, m = time.time() + seconds, w.MSG()
    while time.time() < end:
        while u.PeekMessageW(ctypes.byref(m), None, 0, 0, 1): u.TranslateMessage(ctypes.byref(m)); u.DispatchMessageW(ctypes.byref(m))
        time.sleep(0.002)


def size(hwnd): r = Rect(); u.GetClientRect(hwnd, ctypes.byref(r)); return r.right, r.bottom


failed = checks = 0


def check(what, ok, detail=""):
    global failed, checks
    checks += 1; failed += not ok; print(f"  {'PASS' if ok else 'FAIL'} {what}  ({detail})", flush=True)


def main(bundle):
    path = Path(bundle)
    if path.is_dir(): path = path / "Contents/x86_64-win" / path.name
    dll = k.LoadLibraryExW(str(path.resolve()), None, 8); assert dll, f"cannot load {path}"
    fn = lambda name, res, *a: ctypes.WINFUNCTYPE(res, *a)(k.GetProcAddress(dll, name))
    fn(b"InitDll", ctypes.c_bool)()
    factory = fn(b"GetPluginFactory", P)()
    host = host_object(HOSTAPP, ctypes.WINFUNCTYPE(ctypes.c_int32, P, P)(lambda _, name: (ctypes.memmove(name, "Window test\0".encode("utf-16-le"), 24), 0)[1]),
                       ctypes.WINFUNCTYPE(ctypes.c_int32, P, P, P, P)(lambda *_: 1))
    info, cid = ctypes.create_string_buffer(4096), None
    for i in range(call(factory, 4, ctypes.c_int32)):
        call(factory, 5, ctypes.c_int32, (ctypes.c_int32, i), (P, ctypes.addressof(info)))
        if info.raw[20:].split(b"\0")[0] == b"Audio Module Class": cid = info.raw[:16]
    assert cid, "no audio module class"

    def instance():
        c, e, e_id = P(), P(), ctypes.create_string_buffer(16)
        assert call(factory, 6, ctypes.c_int32, (ctypes.c_char_p, cid), (ctypes.c_char_p, COMPONENT), (P, ctypes.byref(c))) == 0
        assert call(c, 3, ctypes.c_int32, (P, host)) == 0 and call(c, 5, ctypes.c_int32, (P, ctypes.addressof(e_id))) == 0
        assert call(factory, 6, ctypes.c_int32, (ctypes.c_char_p, e_id.raw), (ctypes.c_char_p, CONTROLLER), (P, ctypes.byref(e))) == 0
        assert call(e, 3, ctypes.c_int32, (P, host)) == 0
        a, b = query(c, CONNECTION), query(e, CONNECTION)
        assert call(a, 3, ctypes.c_int32, (P, b)) == 0 and call(b, 3, ctypes.c_int32, (P, a)) == 0
        return c.value, e.value, a, b

    c, e, a, b = instance()
    asked = []
    frame = host_object(FRAME, ctypes.WINFUNCTYPE(ctypes.c_int32, P, P, ctypes.POINTER(Rect))(lambda _, view, r: (asked.append((r[0].right - r[0].left, r[0].bottom - r[0].top)), 0)[1]))
    HWND_TYPE = b"HWND"

    def window(name, before, after, first=None):
        """the sizes told before the view is attached, those told after; the panel of the host has the last one told"""
        view = call(e, 17, P, (ctypes.c_char_p, b"editor")); assert view, "no editor"
        r = Rect(); call(view, 9, ctypes.c_int32, (P, ctypes.byref(r))); start = (r.right - r.left, r.bottom - r.top)
        want = (before + after or [start])[-1]
        parent = u.CreateWindowExW(0x08000080, "STATIC", "", 0x80000000, -9000, -9000, want[0], want[1], None, None, None, None); assert parent
        u.ShowWindow(parent, 4)
        call(view, 12, ctypes.c_int32, (P, frame))
        tell = lambda s: call(view, 10, ctypes.c_int32, (P, ctypes.byref(Rect(0, 0, *s))))
        for s in before: tell(s)
        assert call(view, 4, ctypes.c_int32, (P, parent), (ctypes.c_char_p, HWND_TYPE)) == 0, "attached failed"
        pump(0.05)
        for s in after: tell(s)
        pump(0.15)
        child = u.GetWindow(parent, 5); got = size(child) if child else None
        check(f"{name}: the window in the panel is {want[0]} x {want[1]}", got == want, f"is {got}; opened as {start}")
        call(view, 5, ctypes.c_int32); call(view, 12, ctypes.c_int32, (P, None)); call(view, 2, ctypes.c_uint32); u.DestroyWindow(parent); pump(0.02)
        return got

    window("no size told", [], [])
    window("the size told after the view is attached", [], [(1902, 402)])
    window("the size told before the view is attached", [(1902, 402)], [])
    window("told before and again after", [(1902, 402)], [(1902, 402)])
    window("told before, another one after", [(1902, 402)], [(1200, 700)])
    window("two sizes told before", [(1902, 402), (1300, 500)], [])
    check("the plug-in asked its host for no size that it cannot have", all(900 <= x <= 8192 and 300 <= y <= 8192 for x, y in asked), f"{len(asked)} requests, {sorted(set(asked))}")
    call(a, 4, ctypes.c_int32, (P, b)); call(b, 4, ctypes.c_int32, (P, a))
    for o in (e, c): call(o, 4, ctypes.c_int32)
    print(f"{checks} checks, {failed} failed", flush=True)


main(sys.argv[1])
sys.stdout.flush()
k.TerminateProcess.argtypes = [w.HANDLE, w.UINT]; k.GetCurrentProcess.restype = w.HANDLE
k.TerminateProcess(k.GetCurrentProcess(), 1 if failed else 0)      # (the plug-in's threads belong to the host's process: nothing of it is unloaded here)
