"""Give the packaged launcher its own window class under X11 and XWayland."""

import ctypes as c
import os
from pathlib import Path
import subprocess
import time


class X11:
    def __init__(self):
        self.lib = c.CDLL("libX11.so.6")
        display, window, atom = c.c_void_p, c.c_ulong, c.c_ulong
        self.lib.XOpenDisplay.argtypes = (c.c_char_p,)
        self.lib.XOpenDisplay.restype = display
        self.lib.XCloseDisplay.argtypes = (display,)
        self.lib.XDefaultRootWindow.argtypes = (display,)
        self.lib.XDefaultRootWindow.restype = window
        self.lib.XInternAtom.argtypes = (display, c.c_char_p, c.c_int)
        self.lib.XInternAtom.restype = atom
        self.lib.XGetWindowProperty.argtypes = (
            display, window, atom, c.c_long, c.c_long, c.c_int, atom, c.POINTER(atom),
            c.POINTER(c.c_int), c.POINTER(c.c_ulong), c.POINTER(c.c_ulong), c.POINTER(c.c_void_p),
        )
        self.lib.XChangeProperty.argtypes = (display, window, atom, atom, c.c_int, c.c_int, c.c_char_p, c.c_int)
        self.lib.XFree.argtypes = (c.c_void_p,)
        self.lib.XSync.argtypes = (display, c.c_int)
        self.lib.XSetErrorHandler.argtypes = (c.c_void_p,)
        self.lib.XSetErrorHandler.restype = c.c_void_p

    def property(self, display, window, name, kind):
        actual, size, count, trailing, data = c.c_ulong(), c.c_int(), c.c_ulong(), c.c_ulong(), c.c_void_p()
        status = self.lib.XGetWindowProperty(
            display, window, name, 0, 4096, 0, kind, c.byref(actual), c.byref(size),
            c.byref(count), c.byref(trailing), c.byref(data),
        )
        try:
            if status == 0 and data and actual.value == kind and size.value == 32 and not trailing.value:
                # Xlib returns format-32 values as native unsigned longs.
                return c.cast(data, c.POINTER(c.c_ulong))[:count.value]
            return []
        finally:
            if data:
                self.lib.XFree(data)

    def identify(self, process, exe):
        display = self.lib.XOpenDisplay(None)
        if not display:
            return
        failed = False

        @c.CFUNCTYPE(c.c_int, c.c_void_p, c.c_void_p)
        def x_error(_display, _error):
            # Windows can disappear between listing them and reading their properties.
            nonlocal failed
            failed = True
            return 0

        previous = self.lib.XSetErrorHandler(x_error)
        try:
            def atom(name):
                return self.lib.XInternAtom(display, name, 0)

            root = self.lib.XDefaultRootWindow(display)
            clients, window_type = atom(b"_NET_CLIENT_LIST"), atom(b"WINDOW")
            pid_property, cardinal = atom(b"_NET_WM_PID"), atom(b"CARDINAL")
            try:
                peer = XResource(display)
            except (OSError, AttributeError):
                peer = None
            types, atom_type = atom(b"_NET_WM_WINDOW_TYPE"), atom(b"ATOM")
            normal = atom(b"_NET_WM_WINDOW_TYPE_NORMAL")
            transient_for = atom(b"WM_TRANSIENT_FOR")
            wm_class, string = atom(b"WM_CLASS"), atom(b"STRING")
            app_id = Path(__file__).with_name("desktop-app-id").read_bytes() + b"\0"
            identity = app_id + app_id
            metadata = exe.stat()
            deadline = time.monotonic() + 45
            while process.poll() is None and time.monotonic() < deadline:
                for window in self.property(display, root, clients, window_type):
                    declared_types = self.property(display, window, types, atom_type)
                    # A managed window with neither hint is a normal top-level window.
                    if declared_types and normal not in declared_types:
                        continue
                    if not declared_types and self.property(display, window, transient_for, window_type):
                        continue
                    pid = peer.pid(window) if peer else None
                    if pid is None:
                        pids = self.property(display, window, pid_property, cardinal)
                        pid = pids[0] if len(pids) == 1 else None
                    if pid and runs_launcher(pid, metadata):
                        failed = False
                        # Match the desktop file with one WM_CLASS update. Proton's
                        # initial class uses the game's Steam ID.
                        self.lib.XChangeProperty(display, window, wm_class, string, 8, 0, identity, len(identity))
                        self.lib.XSync(display, 0)
                        if not failed:
                            return
                try:
                    process.wait(timeout=0.25)
                except subprocess.TimeoutExpired:
                    pass
        finally:
            self.lib.XCloseDisplay(display)
            self.lib.XSetErrorHandler(previous)


class XResClientIdSpec(c.Structure):
    _fields_ = [("client", c.c_ulong), ("mask", c.c_uint)]


class XResClientIdValue(c.Structure):
    _fields_ = [("spec", XResClientIdSpec), ("length", c.c_long), ("value", c.c_void_p)]


class XResource:
    """Use the X server's local peer PID, which survives a nested PID namespace."""

    def __init__(self, display):
        self.display = display
        self.lib = c.CDLL("libXRes.so.1")
        query_args = (c.c_void_p, c.POINTER(c.c_int), c.POINTER(c.c_int))
        self.lib.XResQueryExtension.argtypes = query_args
        self.lib.XResQueryVersion.argtypes = query_args
        self.lib.XResQueryClientIds.argtypes = (
            c.c_void_p, c.c_long, c.POINTER(XResClientIdSpec), c.POINTER(c.c_long),
            c.POINTER(c.POINTER(XResClientIdValue)),
        )
        self.lib.XResGetClientPid.argtypes = (c.POINTER(XResClientIdValue),)
        self.lib.XResClientIdsDestroy.argtypes = (c.c_long, c.POINTER(XResClientIdValue))
        self.lib.XResClientIdsDestroy.restype = None
        major, minor = c.c_int(), c.c_int()
        if (not self.lib.XResQueryExtension(display, c.byref(major), c.byref(minor)) or
                not self.lib.XResQueryVersion(display, c.byref(major), c.byref(minor)) or
                (major.value, minor.value) < (1, 2)):
            raise OSError("X server does not provide local peer PIDs")

    def pid(self, window):
        spec = XResClientIdSpec(window, 2)  # LocalClientPid in X-Resource 1.2.
        count, ids = c.c_long(), c.POINTER(XResClientIdValue)()
        try:
            if self.lib.XResQueryClientIds(self.display, 1, c.byref(spec), c.byref(count), c.byref(ids)) == 0:
                for index in range(count.value):
                    pid = self.lib.XResGetClientPid(c.byref(ids[index]))
                    if pid > 0:
                        return pid
        finally:
            if ids:
                self.lib.XResClientIdsDestroy(count, ids)


def runs_launcher(pid, exe, *, proc=Path("/proc")):
    """Check the mapped executable so another Wine window keeps its own class."""
    major, minor = os.major(exe.st_dev), os.minor(exe.st_dev)
    inode = str(exe.st_ino).encode("ascii")
    process = proc / str(pid)
    try:
        with (process / "maps").open("rb") as mappings:
            for line in mappings:
                _, _, _, device, mapped_inode, *paths = line.split(None, 5)
                if mapped_inode != inode:
                    continue
                if tuple(int(part, 16) for part in device.split(b":")) == (major, minor):
                    return True
                # Resolve an ambiguous mapping through the client's mount namespace.
                # The inode on its own could name a file on a different filesystem.
                if paths and paths[0].startswith(b"/"):
                    path = paths[0].rstrip(b"\n")
                    if path.endswith(b" (deleted)"):
                        continue
                    try:
                        mapped = (process / "root" / os.fsdecode(path[1:])).stat()
                    except OSError:
                        continue
                    if os.path.samestat(mapped, exe):
                        return True
    except OSError:
        pass
    return False


def identify_window(process, exe):
    if os.environ.get("DISPLAY"):
        try:
            X11().identify(process, exe)
        except (OSError, AttributeError):
            # The launcher also runs without X11 or access to the X11 socket.
            pass
