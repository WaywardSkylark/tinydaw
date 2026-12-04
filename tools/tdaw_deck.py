#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""TDAW://RANDOM — a standalone, no-server desktop deck.

A native PyQt6 window with an embedded QtWebEngine view.  The Y2K deck page
talks to the Python generator/player over a QWebChannel bridge; there is no
HTTP server, no browser tab and no loopback listener in this path.

Run it with ./tdaw-deck (which uses the bundled runtime), or directly:

    <venv>/bin/python tools/tdaw_deck.py --windowed

The browser/server path remains available separately as `tdaw-random gui`.
"""

from __future__ import annotations

import argparse
import fcntl
import importlib.machinery
import importlib.util
import json
import os
import shutil
import sys
import threading
import time
import traceback
from pathlib import Path

HERE = Path(__file__).resolve().parent
GUI_DIR = HERE / "gui"
ENGINE_PATH = HERE / "tdaw-random"
APP_ID = "org.tinydaw.RandomDeck"
DBUS_PATH = "/org/tinydaw/RandomDeck"
TITLE = "TDAW://RANDOM — Cyber Song Foundry"
LOG_PATH = Path(os.environ.get("TDAW_DECK_LOG", str(Path.home() / ".cache" / "tdaw-deck.log")))
LOCK_PATH = Path(os.environ.get("TDAW_DECK_LOCK", str(Path.home() / ".cache" / "tdaw-deck.lock")))

# Keep NumPy's BLAS from spinning up a thread pool on every launch.  On this
# machine an unrestricted OpenBLAS import takes several seconds; one thread is
# instant, and the deck's renders are small.
for _blas_var in ("OPENBLAS_NUM_THREADS", "OMP_NUM_THREADS", "MKL_NUM_THREADS", "NUMEXPR_NUM_THREADS"):
    os.environ.setdefault(_blas_var, "1")

# QtWebEngine's GPU path is unreliable on hybrid/remote desktops.  The deck is
# a 2D page, so software rendering is the safe default.  Set
# TDAW_DECK_DISABLE_SANDBOX=1 (or pass --no-sandbox) only if the Chromium
# sandbox cannot start on your system.
os.environ.setdefault("QTWEBENGINE_CHROMIUM_FLAGS", "--disable-gpu --disable-dev-shm-usage")
if os.environ.get("TDAW_DECK_DISABLE_SANDBOX") == "1":
    os.environ.setdefault("QTWEBENGINE_DISABLE_SANDBOX", "1")

try:
    from PyQt6.QtCore import (
        QFile, QIODevice, QObject, QPoint, QTimer, QUrl, Qt, pyqtSignal, pyqtSlot,
    )
    from PyQt6.QtGui import QIcon
    from PyQt6.QtWidgets import QApplication, QFileDialog, QMainWindow, QMessageBox
    from PyQt6.QtWebChannel import QWebChannel
    from PyQt6.QtWebEngineCore import QWebEnginePage, QWebEngineSettings
    from PyQt6.QtWebEngineWidgets import QWebEngineView
    from PyQt6.QtDBus import QDBusConnection
except Exception as exc:  # pragma: no cover - only on a missing runtime
    sys.stderr.write(
        "tdaw-deck: the standalone app runtime is missing.\n"
        "  %s\n"
        "Install it with: ./tools/install-deck.sh\n"
        % (exc,)
    )
    raise SystemExit(1)


# --------------------------------------------------------------------------- lock
def acquire_instance_lock():
    """Single instance via a file lock; independent of D-Bus or a server."""
    try:
        LOCK_PATH.parent.mkdir(parents=True, exist_ok=True)
        handle = LOCK_PATH.open("a+")
        fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
        handle.seek(0)
        handle.truncate()
        handle.write(str(os.getpid()))
        handle.flush()
        return handle
    except OSError:
        return None


# --------------------------------------------------------------------------- log
def log(message: str) -> None:
    line = message.rstrip("\n")
    try:
        LOG_PATH.parent.mkdir(parents=True, exist_ok=True)
        with LOG_PATH.open("a", encoding="utf-8") as fh:
            fh.write(line + "\n")
    except OSError:
        pass
    if os.environ.get("TDAW_DECK_VERBOSE") == "1":
        print(line, flush=True)


# ----------------------------------------------------------------------- engine
def load_engine():
    loader = importlib.machinery.SourceFileLoader("tdaw_random_engine", str(ENGINE_PATH))
    spec = importlib.util.spec_from_loader(loader.name, loader)
    if spec is None:
        raise RuntimeError("cannot load the tdaw-random engine")
    module = importlib.util.module_from_spec(spec)
    loader.exec_module(module)
    return module


class Engine:
    """Small wrapper around the standalone generator/player session."""

    def __init__(self, songs_dir: str | None):
        self.module = load_engine()
        default = getattr(self.module, "_default_songs_dir", None)
        if not songs_dir:
            songs_dir = default() if callable(default) else str(Path.home() / "Music" / "tinydaw" / "random")
        self.app = self.module.GuiApp(str(GUI_DIR), str(songs_dir))

    @property
    def songs(self):
        return self.app.songs

    def meta(self):
        data = self.app.meta()
        data["kind"] = "standalone"
        return data

    def library(self):
        return self.app.library()

    def generate(self, data):
        return self.app.generate(data)

    def load(self, name, text):
        return self.app.load(name, text)

    def clear(self):
        return self.app.clear()

    def download_name(self, song, ext):
        return self.app.download_name(song, ext)

    def cleanup(self):
        try:
            self.app.cleanup()
        except Exception:
            pass


class LoggingPage(QWebEnginePage):
    def javaScriptConsoleMessage(self, level, message, line, source):  # noqa: N802
        try:
            log("JS %s %s (%s:%s)" % (level.name, message, source, line))
        except Exception:
            pass


# ----------------------------------------------------------------------- bridge
class DeckBridge(QObject):
    reply = pyqtSignal(str, str)
    _deliver = pyqtSignal(str, str)

    def __init__(self, window: "DeckWindow"):
        super().__init__()
        self.window = window
        self.engine: Engine = window.engine
        self.last_dir = str(Path.home() / "Music" / "tinydaw")
        self._deliver.connect(self._deliver_main, Qt.ConnectionType.QueuedConnection)

    # -- thread-safe response routing
    def _deliver_main(self, rid: str, payload: str):
        self.reply.emit(rid, payload)

    def ok(self, rid: str, data):
        self._deliver.emit(rid, json.dumps({"ok": True, "data": data}))

    def fail(self, rid: str, message: str):
        self._deliver.emit(rid, json.dumps({"ok": False, "error": str(message)}))

    def app_song(self, song):
        out = dict(song)
        rec = self.engine.songs.get(out.get("id"))
        if rec:
            wav = rec.get("wav_path")
            tdaw = rec.get("tdaw_path")
            if wav:
                out["wav_url"] = QUrl.fromLocalFile(os.path.abspath(wav)).toString()
            if tdaw:
                out["tdaw_url"] = QUrl.fromLocalFile(os.path.abspath(tdaw)).toString()
        return out

    def _thread(self, rid, fn, convert=None):
        def work():
            started = time.time()
            try:
                data = fn()
                if convert is not None:
                    data = convert(data)
            except Exception as exc:
                log("bridge error: " + traceback.format_exc())
                self.fail(rid, str(exc))
            else:
                self.ok(rid, data)
            log("bridge worker %.1fs" % (time.time() - started))

        threading.Thread(target=work, daemon=True).start()

    # -- QWebChannel entry point
    @pyqtSlot(str)
    def post(self, raw: str):
        try:
            message = json.loads(raw)
        except Exception:
            return
        rid = str(message.get("id") or "")
        action = message.get("action")
        if action in ("generate", "load", "open", "save"):
            log("bridge request: %s" % action)
        payload = message.get("payload") or {}
        if not isinstance(payload, dict):
            payload = {}
        try:
            if action == "meta":
                self.ok(rid, self.engine.meta())
            elif action == "library":
                songs = [self.app_song(s) for s in self.engine.library().get("songs", [])]
                self.ok(rid, {"songs": songs})
            elif action == "generate":
                self._thread(rid, lambda: self.engine.generate(payload), self.app_song)
            elif action == "load":
                name = str(payload.get("name") or "project.tdaw")
                text = str(payload.get("text") or "")
                self._thread(rid, lambda: self.engine.load(name, text), self.app_song)
            elif action == "clear":
                self.ok(rid, self.engine.clear())
            elif action == "open":
                self.open_project(rid)
            elif action == "save":
                self.save_song(rid, payload)
            elif action == "quit":
                QApplication.quit()
            else:
                self.fail(rid, "Unknown deck action: %s" % action)
        except Exception as exc:
            log("bridge action error: " + traceback.format_exc())
            self.fail(rid, str(exc))

    # -- native file dialogs
    def open_project(self, rid: str):
        path, _ = QFileDialog.getOpenFileName(
            self.window, "Open a tinydaw project", self.last_dir,
            "tinydaw projects (*.tdaw);;All files (*)",
        )
        if not path:
            self.ok(rid, None)
            return
        self.last_dir = os.path.dirname(path)
        try:
            text = Path(path).read_text(encoding="utf-8")
        except Exception as exc:
            self.fail(rid, "Could not read that project: %s" % exc)
            return
        name = os.path.basename(path)
        self._thread(rid, lambda: self.engine.load(name, text), self.app_song)

    def save_song(self, rid: str, payload):
        sid = payload.get("id")
        kind = str(payload.get("kind") or "wav").lower()
        rec = self.engine.songs.get(sid)
        if not rec:
            self.fail(rid, "There is no current song to save.")
            return
        if kind == "tdaw":
            source = rec.get("tdaw_path")
            default = rec.get("tdaw_name") or "song.tdaw"
            label = "Save tinydaw project"
            filt = "tinydaw projects (*.tdaw);;All files (*)"
        else:
            source = rec.get("wav_path")
            default = self.engine.download_name(rec, "wav")
            label = "Export WAV"
            filt = "WAV audio (*.wav);;All files (*)"
        if not source or not os.path.isfile(source):
            self.fail(rid, "The rendered file is no longer available.")
            return
        path, _ = QFileDialog.getSaveFileName(self.window, label, os.path.join(self.last_dir, default), filt)
        if not path:
            self.ok(rid, None)
            return
        self.last_dir = os.path.dirname(path)
        try:
            if os.path.abspath(path) != os.path.abspath(source):
                shutil.copyfile(source, path)
        except Exception as exc:
            self.fail(rid, "Could not save that file: %s" % exc)
            return
        self.ok(rid, {"path": path})


# ----------------------------------------------------------------------- window
class DeckWindow(QMainWindow):
    def __init__(self, engine: Engine, args):
        super().__init__()
        self.engine = engine
        self.args = args
        self.setWindowTitle(TITLE)
        self.setWindowIcon(QIcon(str(GUI_DIR / "icon.png")))
        self.resize(1580, 860)
        log("window: creating web view")
        self.view = QWebEngineView(self)
        log("window: web view created")
        self.view.setPage(LoggingPage(self.view))
        self.view.setContextMenuPolicy(Qt.ContextMenuPolicy.NoContextMenu)
        self.setCentralWidget(self.view)

        settings = self.view.settings()
        settings.setAttribute(QWebEngineSettings.WebAttribute.LocalContentCanAccessFileUrls, True)
        settings.setAttribute(QWebEngineSettings.WebAttribute.LocalContentCanAccessRemoteUrls, False)
        settings.setAttribute(QWebEngineSettings.WebAttribute.PlaybackRequiresUserGesture, False)
        settings.setAttribute(QWebEngineSettings.WebAttribute.JavascriptCanOpenWindows, False)
        settings.setAttribute(QWebEngineSettings.WebAttribute.FullScreenSupportEnabled, True)

        log("window: settings ready; bridge")
        self.bridge = DeckBridge(self)
        channel = QWebChannel(self.view.page())
        channel.registerObject("tdaw", self.bridge)
        self.view.page().setWebChannel(channel)
        log("window: channel ready; loading page")

        self.view.loadFinished.connect(self._load_finished)
        self.view.page().loadStarted.connect(lambda: log("page load started"))
        self.view.load(QUrl.fromLocalFile(str(GUI_DIR / "index.html")))
        log("window: load requested")

        self.smoke_done = False
        self.smoke_polls = 0
        if args.windowed or args.smoke or args.snapshot:
            self.show()
        else:
            self.showMaximized()

    def _load_finished(self, ok):
        log("page load finished: %s" % bool(ok))
        if not ok:
            return
        if self.args.smoke:
            QTimer.singleShot(1200, self._start_smoke)
        elif self.args.snapshot:
            QTimer.singleShot(2500, self._capture_and_quit)

    # -- standalone smoke test / host-rendering proof
    def _start_smoke(self):
        script = (
            "document.querySelector('#seed').value='4242';"
            "document.querySelector('#bars').value='8';"
            "document.querySelector('#generate').click(); true;"
        )
        log("smoke: generating")
        self.view.page().runJavaScript(script)
        self._poll_smoke()

    def _poll_smoke(self):
        if self.smoke_done:
            return
        self.smoke_polls += 1
        if self.smoke_polls > 80:
            self._finish_smoke({"error": "generation timeout"})
            return
        self.view.page().runJavaScript(
            "document.querySelectorAll('#playlist .track').length",
            self._smoke_tracks,
        )

    def _smoke_tracks(self, count):
        if self.smoke_done:
            return
        try:
            count = int(count or 0)
        except Exception:
            count = 0
        if count < 1:
            QTimer.singleShot(500, self._poll_smoke)
            return
        log("smoke: track acquired, playing")
        self.view.page().runJavaScript("document.querySelector('#play').click(); true;")
        QTimer.singleShot(3200, self._sample_smoke)

    def _sample_smoke(self):
        script = (
            "JSON.stringify({"
            "tracks: document.querySelectorAll('#playlist .track').length,"
            "title: document.querySelector('#np-title').textContent,"
            "engine: document.querySelector('#engine').textContent,"
            "time: document.querySelector('#tcur').textContent,"
            "screen: document.querySelector('#screen-time').textContent,"
            "playing: document.querySelector('#play').classList.contains('playing'),"
            "src: (document.querySelector('audio')||{}).src || ''"
            "})"
        )
        self.view.page().runJavaScript(script, self._finish_smoke)

    def _finish_smoke(self, payload):
        if self.smoke_done:
            return
        self.smoke_done = True
        try:
            if not isinstance(payload, str):
                payload = json.dumps(payload)
        except Exception:
            payload = json.dumps({"error": "bad smoke payload"})
        log("smoke: " + payload)
        if self.args.snapshot:
            QTimer.singleShot(350, self._capture_and_quit)
        else:
            QTimer.singleShot(350, QApplication.quit)

    def _capture_and_quit(self):
        path = self.args.snapshot
        if not path:
            QApplication.quit()
            return
        try:
            pixmap = self.view.grab()
            ok = pixmap.save(path)
            log("snapshot: %s %sx%s %s" % (ok, pixmap.width(), pixmap.height(), path))
        except Exception:
            log("snapshot error: " + traceback.format_exc())
        QApplication.quit()

    def closeEvent(self, event):  # noqa: N802
        log("window closed")
        super().closeEvent(event)


# ------------------------------------------------------------------------- main
def build_parser():
    parser = argparse.ArgumentParser(prog="tdaw-deck", description="TDAW://RANDOM standalone desktop deck")
    parser.add_argument("--songs-dir", default="", help="where generated .tdaw files are saved")
    parser.add_argument("--windowed", action="store_true", help="open at 1580x860 instead of maximized")
    parser.add_argument("--no-dbus", action="store_true", help="do not claim the desktop D-Bus name")
    parser.add_argument("--smoke", action="store_true", help="automated generate/play test, then exit")
    parser.add_argument("--snapshot", default="", help="save a PNG snapshot of the window and exit")
    return parser


def main(argv=None):
    args = build_parser().parse_args(argv)
    log("=== tdaw-deck start %s ===" % " ".join(sys.argv))
    log("display=%r wayland=%r flags=%r" % (
        os.environ.get("DISPLAY"), os.environ.get("WAYLAND_DISPLAY"),
        os.environ.get("QTWEBENGINE_CHROMIUM_FLAGS"),
    ))

    QApplication.setApplicationName("TDAW://RANDOM")
    QApplication.setApplicationDisplayName("TDAW://RANDOM")
    QApplication.setOrganizationName("tinydaw")
    QApplication.setDesktopFileName("tdaw-deck")

    log("creating QApplication")
    app = QApplication(sys.argv[:1])
    log("QApplication ready")

    lock = acquire_instance_lock()
    if lock is None:
        log("another TDAW://RANDOM instance is already running")
        return 0

    bus = None
    claimed = False
    if not args.no_dbus:
        bus = QDBusConnection.sessionBus()
        claimed = bus.isConnected() and bus.registerService(APP_ID)
        if claimed:
            log("claimed dbus name %s" % APP_ID)
        else:
            # The file lock already guarantees a single instance; a stale
            # D-Bus name must not stop the app from opening.
            log("dbus name unavailable; continuing")

    try:
        engine = Engine(args.songs_dir or None)
    except Exception as exc:
        log("engine startup failed: " + traceback.format_exc())
        QMessageBox.critical(None, "TDAW://RANDOM", "The deck engine could not start:\n\n%s" % exc)
        return 1

    log("engine ready; creating window")
    app.aboutToQuit.connect(engine.cleanup)
    window = DeckWindow(engine, args)
    log("window created")

    if claimed:
        bus.registerObject(DBUS_PATH, window, QDBusConnection.RegisterOption.ExportAllSlots)

    if args.snapshot:
        # A hard stop in case the page never loads.
        QTimer.singleShot(30000, lambda: (log("snapshot watchdog"), QApplication.quit()))
    elif args.smoke:
        QTimer.singleShot(45000, lambda: (log("smoke watchdog"), QApplication.quit()))
    log("entering event loop")
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
