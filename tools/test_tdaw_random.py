#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Checks for tools/tdaw-random.  Run: python3 tools/test_tdaw_random.py"""

import importlib.machinery
import importlib.util
import json
import os
import tempfile
import threading
import unittest
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
LOADER = importlib.machinery.SourceFileLoader("tdaw_random", os.path.join(HERE, "tdaw-random"))
SPEC = importlib.util.spec_from_loader("tdaw_random", LOADER)
M = importlib.util.module_from_spec(SPEC)
LOADER.exec_module(M)


class ComposeTest(unittest.TestCase):
    def test_every_style_writes_a_valid_project(self):
        with tempfile.TemporaryDirectory() as tmp:
            for genre in sorted(M.GENRES):
                with self.subTest(genre=genre):
                    comp = M.Composer(seed=11, genre=genre, bars=16)
                    song = comp.compose()
                    path = os.path.join(tmp, genre + ".tdaw")
                    song.write(path)
                    p = M.load_tdaw(path)
                    self.assertEqual(p.bpm, song.bpm)
                    self.assertEqual(p.rate, 48000)
                    self.assertTrue(p.samples, "no sounds")
                    self.assertTrue(p.clips, "no clips")
                    self.assertTrue(p.notes, "no notes")
                    self.assertTrue(p.tracks)
                    # every clip points at a real sound and a real track
                    for c in p.clips:
                        self.assertGreaterEqual(c["sample"], 0)
                        self.assertLess(c["sample"], len(p.samples))
                        self.assertGreaterEqual(c["track"], 0)
                        self.assertLess(c["track"], len(p.tracks))
                        self.assertGreater(c["length"], 0)
                    # the sections cover the whole song exactly
                    end = 0
                    for sec in sorted(song.sections):
                        self.assertEqual(sec[0], end)
                        end += sec[1]
                    self.assertEqual(end, comp.bars)
                    # note clips have notes, and the chord track is inside the song
                    pats = {c["pattern"] for c in p.clips if c["pattern"] > 0}
                    self.assertTrue(pats)
                    self.assertTrue(all(pattern in p.notes for pattern in pats))
                    for at, length, root, typ, bass in song.harmony:
                        self.assertGreaterEqual(at, 0)
                        self.assertLessEqual(at, comp.bars * 4)
                        self.assertGreater(length, 0)
                        self.assertTrue(0 <= root < 12)
                        self.assertTrue(0 <= typ < len(M.CHORD_NAMES))

    def test_seed_is_deterministic(self):
        with tempfile.TemporaryDirectory() as tmp:
            a = os.path.join(tmp, "a.tdaw")
            b = os.path.join(tmp, "b.tdaw")
            for path in (a, b):
                M.Composer(seed=1234, genre="trap", bars=16).compose().write(path)
            with open(a, "rb") as fa, open(b, "rb") as fb:
                self.assertEqual(fa.read(), fb.read())

    def test_seed_changes_the_song(self):
        with tempfile.TemporaryDirectory() as tmp:
            a, b = os.path.join(tmp, "a.tdaw"), os.path.join(tmp, "b.tdaw")
            M.Composer(seed=1, genre="house", bars=16).compose().write(a)
            M.Composer(seed=2, genre="house", bars=16).compose().write(b)
            with open(a, "rb") as fa, open(b, "rb") as fb:
                self.assertNotEqual(fa.read(), fb.read())

    def test_cli_key_and_bars(self):
        comp = M.Composer(seed=3, genre="techno", bars=12, bpm=101, key="F# dorian",
                          title="A Title")
        self.assertEqual((comp.key_root, comp.scale_name), (6, "dorian"))
        self.assertEqual(comp.bpm, 101.0)
        self.assertEqual(comp.title, "A Title")
        self.assertEqual(sum(b for _, b, _ in comp.plan()), 12)

    def test_errors(self):
        with self.assertRaises(SystemExit):
            M.Composer(seed=1, genre="polka")
        with self.assertRaises(SystemExit):
            M.Composer(seed=1, bars=10)
        with self.assertRaises(SystemExit):
            M.parse_key("H major")
        with self.assertRaises(M.TdawError):
            M.load_tdaw(os.path.join(HERE, "no-such-file.tdaw"))


@unittest.skipIf(M.np is None, "numpy is needed for the player")
class PlayerTest(unittest.TestCase):
    def test_player_renders_the_song(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "song.tdaw")
            comp = M.Composer(seed=5, genre="house", bars=8)
            comp.compose().write(path)
            project = M.load_tdaw(path)
            audio = M.Renderer(project).render()
            self.assertGreater(len(audio), 1000)
            self.assertTrue(M.np.isfinite(audio).all())
            self.assertGreater(float(M.np.abs(audio).max()), 0.01)
            self.assertEqual(audio.shape[1], 2)

    def test_player_plays_generated_parts(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "song.tdaw")
            M.Composer(seed=6, genre="chiptune", bars=8).compose().write(path)
            wav = os.path.join(tmp, "song.wav")
            M.play_project(path, wav, do_play=False, quiet=True)
            self.assertTrue(os.path.getsize(wav) > 1000)


@unittest.skipIf(M.np is None, "numpy is needed for the deck")
class GuiTest(unittest.TestCase):
    def test_deck_app_generates_loads_and_clears(self):
        with tempfile.TemporaryDirectory() as songs_dir:
            app = M.GuiApp(os.path.join(HERE, "gui"), songs_dir)
            try:
                self.assertTrue(os.path.isfile(os.path.join(HERE, "gui", "index.html")))
                self.assertTrue(os.path.isfile(os.path.join(HERE, "gui", "style.css")))
                self.assertTrue(os.path.isfile(os.path.join(HERE, "gui", "app.js")))
                info = app.generate({"genre": "house", "seed": 3, "bars": 8})
                self.assertEqual(info["bars"], 8)
                self.assertEqual(info["seed"], 3)
                self.assertEqual(info["genre"], "house")
                self.assertGreater(info["duration"], 1)
                self.assertTrue(os.path.isfile(info["saved_as"]))
                self.assertTrue(os.path.isfile(app.songs[info["id"]]["wav_path"]))
                self.assertTrue(all(0.0 <= v <= 1.0 for v in info["peaks"]))
                self.assertGreater(max(info["peaks"]), 0.1)
                self.assertEqual(len(info["peaks"]), 420)
                with open(info["saved_as"], encoding="utf-8") as fh:
                    text = fh.read()
                self.assertTrue(text.startswith("tinydaw-project"))
                loaded = app.load("copy.tdaw", text)
                self.assertEqual(loaded["source"], "project")
                self.assertEqual(len(app.library()["songs"]), 2)
                app.clear()
                self.assertEqual(len(app.library()["songs"]), 0)
            finally:
                app.cleanup()

    def test_deck_http_api(self):
        with tempfile.TemporaryDirectory() as songs_dir:
            app = M.GuiApp(os.path.join(HERE, "gui"), songs_dir)
            server = M.ThreadingHTTPServer(("127.0.0.1", 0), M.GuiHandler)
            server.app = app
            server.daemon_threads = True
            thread = threading.Thread(target=server.serve_forever, daemon=True)
            thread.start()
            base = "http://127.0.0.1:%d" % server.server_address[1]
            try:
                with urllib.request.urlopen(base + "/api/meta", timeout=10) as r:
                    meta = json.load(r)
                self.assertGreaterEqual(len(meta["genres"]), 8)
                with urllib.request.urlopen(base + "/", timeout=10) as r:
                    html = r.read()
                    self.assertIn(b"TDAW://RANDOM", html)
                    self.assertIn("Content-Security-Policy", r.headers)
                req = urllib.request.Request(
                    base + "/api/generate",
                    data=json.dumps({"genre": "trap", "seed": 9, "bars": 8}).encode(),
                    headers={"Content-Type": "application/json"}, method="POST")
                song = json.load(urllib.request.urlopen(req, timeout=90))
                self.assertEqual(song["genre"], "trap")
                with urllib.request.urlopen(base + song["wav_url"], timeout=10) as r:
                    self.assertEqual(r.status, 200)
                    self.assertTrue(r.read(16).startswith(b"RIFF"))
                req = urllib.request.Request(base + song["wav_url"],
                                             headers={"Range": "bytes=0-99"})
                with urllib.request.urlopen(req, timeout=10) as r:
                    self.assertEqual(r.status, 206)
                    self.assertEqual(len(r.read()), 100)
                bad = urllib.request.Request(
                    base + "/api/generate",
                    data=json.dumps({"genre": "polka", "bars": 8}).encode(),
                    headers={"Content-Type": "application/json"}, method="POST")
                with self.assertRaises(urllib.error.HTTPError) as caught:
                    urllib.request.urlopen(bad, timeout=10)
                self.assertEqual(caught.exception.code, 400)
                caught.exception.close()
            finally:
                server.shutdown()
                server.server_close()
                app.cleanup()


if __name__ == "__main__":
    unittest.main(verbosity=2)
