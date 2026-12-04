/* TDAW://RANDOM — cyber deck front end */
(function () {
  "use strict";

  const $ = (s, r = document) => r.querySelector(s);
  const el = {
    space: $("#space"), clock: $("#clock"),
    genres: $("#genres"), styleNote: $("#style-note"),
    seed: $("#seed"), dice: $("#dice"), bars: $("#bars"), bpm: $("#bpm"), key: $("#key"),
    keys: $("#keys"), title: $("#title"), generate: $("#generate"), sourceStatus: $("#source-status"),
    engine: $("#engine"), wave: $("#wave"), disc: $("#disc"), screenStatus: $("#screen-status"),
    screenTime: $("#screen-time"), npTitle: $("#np-title"), npSub: $("#np-sub"),
    npSeed: $("#np-seed"), npSource: $("#np-source"), prev: $("#prev"), stop: $("#stop"),
    play: $("#play"), next: $("#next"), tcur: $("#tcur"), tdur: $("#tdur"),
    volume: $("#volume"), seek: $("#seek"), seekFill: $("#seek-fill"), open: $("#open"),
    dlTdaw: $("#dl-tdaw"), dlWav: $("#dl-wav"), warn: $("#warn"), spectrum: $("#spectrum"),
    count: $("#count"), playlist: $("#playlist"), clear: $("#clear"), savedDir: $("#saved-dir"),
    footStatus: $("#foot-status"), overlay: $("#overlay"), overlayStatus: $("#overlay-status"),
    toast: $("#toast"), file: $("#file"), live: $(".live"),
    channels: $("#channels"), telePeak: $("#tele-peak"), log: $("#log"), logCount: $("#log-count"),
    screenFormat: $("#screen-format"), footFormat: $("#foot-format"),
  };

  const audio = new Audio();
  audio.preload = "metadata";
  audio.volume = 0.85;

  /* ---------------------------------------------------------- embedded bridge
     In the standalone app QtWebEngine provides qt.webChannelTransport and the
     qwebchannel.js shim exposes QWebChannel.  The browser/server path has no
     transport, so it keeps using fetch(). */
  const QT_TRANSPORT = typeof QWebChannel !== "undefined" && window.qt && window.qt.webChannelTransport;
  const IS_APP = !!QT_TRANSPORT;
  const appPending = new Map();
  let appReqN = 0;
  const qtReady = new Promise((resolve) => {
    if (!QT_TRANSPORT) { resolve(null); return; }
    new QWebChannel(qt.webChannelTransport, (channel) => {
      const bridge = channel.objects.tdaw;
      bridge.reply.connect((id, payload) => {
        const pending = appPending.get(id);
        if (!pending) return;
        appPending.delete(id);
        let msg = null;
        try { msg = JSON.parse(payload); } catch (e) { /* ignore */ }
        if (msg && msg.ok) pending.resolve(msg.data);
        else pending.reject(new Error((msg && msg.error) || "The deck engine failed."));
      });
      resolve(bridge);
    });
  });

  function appRequest(action, payload) {
    return qtReady.then((bridge) => new Promise((resolve, reject) => {
      if (!bridge) { reject(new Error("The standalone deck bridge is not ready.")); return; }
      const id = "q" + (++appReqN);
      appPending.set(id, { resolve, reject });
      bridge.post(JSON.stringify({ id, action, payload: payload || {} }));
    }));
  }

  const state = {
    meta: null, songs: [], current: null, genre: "", busy: false, playing: false,
    seeking: false, ctx: null, analyser: null, bins: null, srcNode: null,
    toastTimer: 0, overlayTimer: 0, overlayIndex: 0, lastIdleDraw: 0, lastMeterText: 0,
    logN: 0, channels: [], stars: [],
    reduceMotion: window.matchMedia("(prefers-reduced-motion: reduce)").matches,
  };

  const OVERLAY_LINES = [
    "ALLOCATING OSCILLATORS", "VOICING CHORDS", "TUNING THE KICK", "ROUTING DELAY BUS",
    "SPINNING CHROME PLATTERS", "ENCODING 16-BIT AUDIO", "POLISHING THE UI",
  ];

  /* ------------------------------------------------------------------ helpers */
  function clamp(v, a, b) { return v < a ? a : v > b ? b : v; }

  function fmt(seconds) {
    if (!isFinite(seconds) || seconds < 0) seconds = 0;
    const s = Math.floor(seconds % 60), m = Math.floor(seconds / 60);
    return m + ":" + String(s).padStart(2, "0");
  }

  function slug(s) {
    return String(s || "song").toLowerCase().replace(/[^a-z0-9]+/g, "-").replace(/^-+|-+$/g, "") || "song";
  }

  function toast(message, kind) {
    el.toast.textContent = message;
    el.toast.className = "toast show" + (kind === "ok" ? " ok" : "");
    clearTimeout(state.toastTimer);
    state.toastTimer = setTimeout(() => { el.toast.className = "toast"; }, 4800);
  }

  function setLive(text) {
    el.live.innerHTML = "<i></i> " + text;
  }

  async function api(url, options) {
    if (IS_APP) {
      const u = String(url).split("?")[0];
      if (u === "/api/meta") return appRequest("meta");
      if (u === "/api/library") return appRequest("library");
      if (u === "/api/clear") return appRequest("clear");
      if (u === "/api/generate") {
        let body = {};
        try { body = JSON.parse((options && options.body) || "{}"); } catch (e) { /* ignore */ }
        return appRequest("generate", body);
      }
      if (u === "/api/load") {
        let body = {};
        try { body = JSON.parse((options && options.body) || "{}"); } catch (e) { /* ignore */ }
        return appRequest("load", body);
      }
      throw new Error("That action is not available in the standalone deck.");
    }
    const r = await fetch(url, options);
    let data = null;
    try { data = await r.json(); } catch (e) { /* not json */ }
    if (!r.ok) throw new Error((data && data.error) || ("request failed (" + r.status + ")"));
    return data;
  }

  /* ------------------------------------------------------------------ boot */
  async function init() {
    bindEvents();
    state.channels = Array.from(el.channels.querySelectorAll(".channel")).map((c) => ({
      bar: c.querySelector(".meter i"), db: c.querySelector(".ch-db"),
    }));
    tickClock();
    setInterval(tickClock, 1000);
    startSpace();
    if (state.reduceMotion) document.body.classList.add("reduced");
    await loadMeta();
    try {
      const lib = await api("/api/library");
      if (lib && lib.songs && lib.songs.length) {
        state.songs = lib.songs;
        renderPlaylist();
        select(state.songs[0], false);
      }
    } catch (e) { /* an empty archive is fine */ }
    requestAnimationFrame(loop);
  }

  async function loadMeta() {
    try {
      state.meta = await api("/api/meta");
      buildGenres();
      buildKeys();
      el.savedDir.textContent = state.meta.songs_dir;
      el.savedDir.title = state.meta.songs_dir;
      el.sourceStatus.textContent = "CONNECTED // AWAITING PARAMETERS";
      el.footStatus.textContent = "SYSTEM READY";
      logEvent("SYS", "deck online // " + state.meta.songs_dir.split("/").pop());
    } catch (e) {
      el.sourceStatus.textContent = "LINK DOWN";
      el.footStatus.textContent = "DECK OFFLINE";
      toast((IS_APP ? "The standalone deck could not start: " : "Can't reach the deck server: ") + e.message);
    }
  }

  function buildGenres() {
    el.genres.innerHTML = "";
    const all = [{ name: "", bpm: null, scales: [] }].concat(state.meta ? state.meta.genres : []);
    all.forEach((g) => {
      const b = document.createElement("button");
      b.type = "button";
      b.className = "genre-chip" + ((g.name || "") === state.genre ? " active" : "");
      b.setAttribute("role", "option");
      b.setAttribute("aria-selected", String((g.name || "") === state.genre));
      b.dataset.genre = g.name || "";
      const name = document.createElement("span");
      name.textContent = g.name ? g.name.toUpperCase() : "SURPRISE";
      const small = document.createElement("small");
      small.textContent = g.bpm ? (g.bpm[0] + "–" + g.bpm[1] + " BPM") : "ANY STYLE";
      b.appendChild(name);
      b.appendChild(small);
      b.addEventListener("click", () => {
        state.genre = g.name || "";
        Array.from(el.genres.children).forEach((c) => {
          const on = c === b;
          c.classList.toggle("active", on);
          c.setAttribute("aria-selected", String(on));
        });
        el.styleNote.textContent = g.name ? g.name.toUpperCase() : "RANDOM";
        el.sourceStatus.textContent = "STYLE LOCKED // " + (g.name ? g.name.toUpperCase() : "RANDOM");
      });
      el.genres.appendChild(b);
    });
  }

  function setGenre(name) {
    state.genre = name || "";
    Array.from(el.genres.children).forEach((c) => {
      const on = (c.dataset.genre || "") === state.genre;
      c.classList.toggle("active", on);
      c.setAttribute("aria-selected", String(on));
    });
    el.styleNote.textContent = state.genre ? state.genre.toUpperCase() : "RANDOM";
  }

  function logEvent(kind, message) {
    if (!el.log) return;
    const d = new Date();
    const ts = [d.getHours(), d.getMinutes(), d.getSeconds()]
      .map((v) => String(v).padStart(2, "0")).join(":");
    const line = document.createElement("div");
    line.className = "log-line";
    const t = document.createElement("span"); t.className = "t"; t.textContent = ts;
    const k = document.createElement("span"); k.className = "k"; k.textContent = kind;
    const m = document.createElement("span"); m.className = "m"; m.textContent = message;
    line.appendChild(t); line.appendChild(k); line.appendChild(m);
    el.log.prepend(line);
    while (el.log.children.length > 6) el.log.lastChild.remove();
    state.logN += 1;
    if (el.logCount) el.logCount.textContent = String(state.logN).padStart(2, "0");
  }

  function buildKeys() {
    if (!state.meta) return;
    el.keys.innerHTML = "";
    const scales = state.meta.scales || ["minor", "major"];
    state.meta.note_names.forEach((n) => {
      scales.forEach((s) => {
        const o = document.createElement("option");
        o.value = n + " " + s;
        el.keys.appendChild(o);
      });
    });
  }

  function tickClock() {
    const d = new Date();
    el.clock.textContent = [d.getHours(), d.getMinutes(), d.getSeconds()]
      .map((v) => String(v).padStart(2, "0")).join(":");
  }

  /* ------------------------------------------------------------------ generating */
  function readForm() {
    const seedText = el.seed.value.trim();
    const bpmText = el.bpm.value.trim();
    if (seedText && !/^\d+$/.test(seedText)) throw new Error("The seed must be a whole number.");
    if (bpmText && !/^\d+$/.test(bpmText)) throw new Error("The tempo must be a whole number.");
    if (bpmText && (Number(bpmText) < 20 || Number(bpmText) > 999)) throw new Error("The tempo must be between 20 and 999.");
    return {
      genre: state.genre || "",
      seed: seedText ? Number(seedText) : null,
      bars: Number(el.bars.value) || 16,
      bpm: bpmText ? Number(bpmText) : null,
      key: el.key.value.trim() || null,
      title: el.title.value.trim() || null,
    };
  }

  async function generate() {
    if (state.busy) return;
    let form;
    try { form = readForm(); } catch (e) { toast(e.message); return; }
    ensureAudioGraph();                       // keep the browser's gesture
    setBusy(true);
    showOverlay();
    el.engine.textContent = "BUSY";
    el.footStatus.textContent = "RENDERING SIGNAL";
    el.sourceStatus.textContent = "SYNTHESIZING…";
    setLive("NOW DECODING");
    try {
      const song = await api("/api/generate", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify(form),
      });
      hideOverlay();
      el.seed.value = song.seed != null ? String(song.seed) : el.seed.value;
      addSong(song, true);
      logEvent("GEN", song.title + " // seed " + song.seed + " // " + song.genre);
      el.sourceStatus.textContent = "SONG ACQUIRED // SEED " + song.seed;
      el.footStatus.textContent = "TRANSMISSION COMPLETE";
      toast('"' + song.title + '" acquired — ' + fmt(song.duration), "ok");
    } catch (e) {
      hideOverlay();
      el.engine.textContent = "FAULT";
      el.sourceStatus.textContent = "SYNTHESIS FAULT";
      el.footStatus.textContent = "SIGNAL LOST";
      toast(e.message);
    } finally {
      setBusy(false);
    }
  }

  function setBusy(on) {
    state.busy = on;
    el.generate.disabled = on;
    el.open.disabled = on;
    el.generate.querySelector(".gen-arrow").textContent = on ? "…" : "▸";
  }

  function showOverlay() {
    state.overlayIndex = 0;
    el.overlayStatus.textContent = OVERLAY_LINES[0];
    el.overlay.classList.remove("hidden");
    clearInterval(state.overlayTimer);
    state.overlayTimer = setInterval(() => {
      state.overlayIndex = (state.overlayIndex + 1) % OVERLAY_LINES.length;
      el.overlayStatus.textContent = OVERLAY_LINES[state.overlayIndex];
    }, 1200);
  }

  function hideOverlay() {
    el.overlay.classList.add("hidden");
    clearInterval(state.overlayTimer);
  }

  /* ------------------------------------------------------------------ the archive */
  function addSong(song, autoplay) {
    const i = state.songs.findIndex((s) => s.id === song.id);
    if (i >= 0) state.songs.splice(i, 1);
    state.songs.unshift(song);
    if (state.songs.length > 40) state.songs.pop();
    renderPlaylist();
    select(song, autoplay);
  }

  function renderPlaylist() {
    el.playlist.innerHTML = "";
    el.count.textContent = String(state.songs.length);
    if (!state.songs.length) {
      const d = document.createElement("div");
      d.className = "empty";
      d.innerHTML = "ARCHIVE EMPTY<br><span>GENERATE SOMETHING</span>";
      el.playlist.appendChild(d);
      return;
    }
    state.songs.forEach((song, i) => {
      const b = document.createElement("button");
      b.type = "button";
      b.className = "track" + (state.current && state.current.id === song.id ? " active" : "");
      b.dataset.id = song.id;
      const num = document.createElement("span");
      num.className = "num";
      num.textContent = String(i + 1).padStart(2, "0");
      const body = document.createElement("span");
      body.className = "body";
      const name = document.createElement("span");
      name.className = "name";
      name.textContent = song.title;
      const meta = document.createElement("span");
      meta.className = "meta";
      meta.textContent = [song.genre, song.key, song.bpm ? song.bpm + " BPM" : ""]
        .filter(Boolean).join("  ·  ").toUpperCase();
      body.appendChild(name);
      body.appendChild(meta);
      const dur = document.createElement("span");
      dur.className = "dur";
      dur.textContent = fmt(song.duration);
      b.appendChild(num);
      b.appendChild(body);
      b.appendChild(dur);
      b.addEventListener("click", () => { select(song, true); });
      el.playlist.appendChild(b);
    });
    for (let i = state.songs.length; i < 6; i++) {
      const slot = document.createElement("div");
      slot.className = "slot";
      slot.textContent = "EMPTY SLOT " + String(i + 1).padStart(2, "0");
      el.playlist.appendChild(slot);
    }
  }

  function select(song, autoplay) {
    state.current = song;
    audio.pause();
    audio.src = song.wav_url;
    audio.load();
    el.npTitle.textContent = song.title;
    el.npTitle.dataset.text = song.title;
    el.npSub.textContent = [song.genre, song.key, song.bpm ? song.bpm + " BPM" : "", song.bars ? song.bars + " BARS" : ""]
      .filter(Boolean).join("  ·  ").toUpperCase();
    el.npSeed.textContent = "SEED " + (song.seed == null ? "—" : song.seed);
    el.npSource.textContent = song.source === "project" ? "PROJECT FILE" : "GENERATED";
    el.screenStatus.textContent = "READY // " + (song.source === "project" ? "PROJECT" : "RANDOM");
    const khz = Math.round((song.rate || 48000) / 100) / 10;
    el.screenFormat.textContent = "WAV / " + khz + "K / 16-BIT";
    el.footFormat.textContent = "16-BIT · " + khz + " KHZ";
    el.engine.textContent = "READY";
    if (song.source === "generated") {
      if (song.genre) setGenre(song.genre);
      if (song.seed != null) el.seed.value = String(song.seed);
      if (song.bars && Array.from(el.bars.options).some((o) => o.value === String(song.bars))) {
        el.bars.value = String(song.bars);
      }
    }
    el.sourceStatus.textContent = "DECK READY // SONG IN DECK";
    logEvent("LOAD", song.title + " // " + (song.genre || "project"));
    el.tdur.textContent = fmt(song.duration);
    el.tcur.textContent = "0:00";
    el.screenTime.textContent = "0:00 / " + fmt(song.duration);
    el.seek.value = "0";
    el.seekFill.style.width = "0%";
    setWarn(song.warnings || []);
    setLinks(song);
    el.savedDir.textContent = song.saved_as ? song.saved_as.split("/").pop() : "";
    el.savedDir.title = song.saved_as || "";
    drawWave(song.peaks || null, 0);
    if (state.meta && state.meta.songs_dir) {
      el.savedDir.textContent = song.saved_as ? song.saved_as.replace(state.meta.songs_dir + "/", "") : "";
    }
    renderPlaylist();
    const active = el.playlist.querySelector('.track[data-id="' + song.id + '"]');
    if (active) active.classList.add("active");
    if (autoplay) play();
    setMediaSession(song);
  }

  function setLinks(song) {
    el.dlWav.classList.remove("is-off");
    el.dlTdaw.classList.remove("is-off");
    if (IS_APP) {
      el.dlWav.href = "#";
      el.dlTdaw.href = "#";
      el.dlWav.removeAttribute("download");
      el.dlTdaw.removeAttribute("download");
      return;
    }
    el.dlWav.href = song.wav_url + "?download=1";
    el.dlWav.download = slug(song.title) + ".wav";
    el.dlTdaw.href = song.tdaw_url + "?download=1";
    el.dlTdaw.download = song.tdaw_name || (slug(song.title) + ".tdaw");
  }

  function setWarn(warnings) {
    if (!warnings || !warnings.length) {
      el.warn.textContent = "";
      el.warn.title = "";
      return;
    }
    el.warn.textContent = "NOTE: " + warnings.join(" · ");
    el.warn.title = warnings.join("\n");
  }

  function clearArchive() {
    if (state.busy) return;
    state.songs = [];
    state.current = null;
    audio.pause();
    audio.removeAttribute("src");
    audio.load();
    el.playlist.innerHTML = "";
    renderPlaylist();
    el.npTitle.textContent = "AWAITING INPUT";
    el.npTitle.dataset.text = "AWAITING INPUT";
    el.npSub.textContent = "GENERATE A SONG TO BEGIN";
    el.npSeed.textContent = "SEED —";
    el.npSource.textContent = "—";
    el.tcur.textContent = "0:00";
    el.tdur.textContent = "0:00";
    el.screenTime.textContent = "0:00 / 0:00";
    el.screenStatus.textContent = "NO SIGNAL";
    el.engine.textContent = "STANDBY";
    el.seek.value = "0";
    el.seekFill.style.width = "0%";
    el.dlTdaw.classList.add("is-off");
    el.dlWav.classList.add("is-off");
    el.dlTdaw.removeAttribute("href");
    el.dlWav.removeAttribute("href");
    el.warn.textContent = "";
    el.disc.classList.remove("on");
    setLive("NOW DECODING");
    drawWave(null, 0);
    api("/api/clear", { method: "POST", headers: { "Content-Type": "application/json" }, body: "{}" })
      .catch(() => {});
    logEvent("CLR", "archive cleared");
    toast("Archive cleared.", "ok");
  }

  /* ------------------------------------------------------------------ audio */
  function ensureAudioGraph() {
    if (state.ctx) {
      if (state.ctx.state === "suspended") state.ctx.resume().catch(() => {});
      return;
    }
    try {
      const Ctx = window.AudioContext || window.webkitAudioContext;
      if (!Ctx) return;
      state.ctx = new Ctx();
      state.srcNode = state.ctx.createMediaElementSource(audio);
      state.analyser = state.ctx.createAnalyser();
      state.analyser.fftSize = 1024;
      state.analyser.smoothingTimeConstant = 0.82;
      state.bins = new Uint8Array(state.analyser.frequencyBinCount);
      state.srcNode.connect(state.analyser);
      state.analyser.connect(state.ctx.destination);
    } catch (e) { /* Safari and friends: fall back to plain audio */ }
  }

  function play() {
    if (!state.current) { generate(); return; }
    ensureAudioGraph();
    logEvent("PLAY", state.current.title);
    const p = audio.play();
    if (p && p.catch) {
      p.catch(() => {
        setPlaying(false);
        el.screenStatus.textContent = "PRESS PLAY // READY";
        toast("The deck held the audio. Press PLAY to start.", "ok");
      });
    }
  }

  function pause() {
    audio.pause();
  }

  function toggle() {
    if (!state.current) { generate(); return; }
    if (audio.paused) play(); else pause();
  }

  function stop() {
    audio.pause();
    try { audio.currentTime = 0; } catch (e) { /* no source yet */ }
    updateSeek();
    setPlaying(false);
    logEvent("STOP", state.current ? state.current.title : "deck");
    el.engine.textContent = "STOPPED";
    el.screenStatus.textContent = "STOPPED // READY";
    setLive("NOW DECODING");
  }

  function step(delta) {
    if (!state.songs.length) return;
    const i = state.current ? state.songs.findIndex((s) => s.id === state.current.id) : -1;
    const n = state.songs.length;
    select(state.songs[(i + delta + n) % n], true);
  }

  function setPlaying(on) {
    state.playing = on;
    el.play.classList.toggle("playing", on);
    el.disc.classList.toggle("on", on);
    if (on) {
      el.engine.textContent = "PLAYING";
      el.screenStatus.textContent = "DECODING AUDIO";
      el.footStatus.textContent = "SIGNAL LIVE";
      setLive("NOW PLAYING");
    } else {
      el.engine.textContent = state.current ? "PAUSED" : "STANDBY";
      el.footStatus.textContent = "SYSTEM READY";
      setLive("NOW DECODING");
    }
  }

  function updateSeek() {
    const dur = isFinite(audio.duration) && audio.duration > 0 ? audio.duration : (state.current ? state.current.duration : 0);
    const t = isFinite(audio.currentTime) ? audio.currentTime : 0;
    const p = dur > 0 ? clamp(t / dur, 0, 1) : 0;
    if (!state.seeking) el.seek.value = String(Math.round(p * 1000));
    el.seekFill.style.width = (p * 100).toFixed(2) + "%";
    el.tcur.textContent = fmt(t);
    el.tdur.textContent = fmt(dur);
    el.screenTime.textContent = fmt(t) + " / " + fmt(dur);
    if (state.current) drawWave(state.current.peaks || null, p);
  }

  function setVolume(v) {
    v = clamp(Number(v) || 0, 0, 1);
    audio.volume = v;
    el.volume.value = String(v);
    paintRange(el.volume, v);
    try { localStorage.setItem("tdaw-random-volume", String(v)); } catch (e) { /* ignore */ }
  }

  function paintRange(input, pct) {
    input.style.background = "linear-gradient(90deg, rgba(110,247,255,.85) 0 " +
      (pct * 100).toFixed(1) + "%, rgba(255,255,255,.12) " + (pct * 100).toFixed(1) + "% 100%)";
  }

  function seekTo(value) {
    const dur = isFinite(audio.duration) && audio.duration > 0 ? audio.duration : (state.current ? state.current.duration : 0);
    if (dur > 0) {
      const t = clamp(value / 1000, 0, 1) * dur;
      try { audio.currentTime = t; } catch (e) { /* ignore */ }
      updateSeek();
    }
  }

  function setMediaSession(song) {
    if (!("mediaSession" in navigator) || !window.MediaMetadata) return;
    try {
      navigator.mediaSession.metadata = new MediaMetadata({
        title: song.title, artist: "tdaw-random", album: "CYBER SONG FOUNDRY",
      });
      navigator.mediaSession.setActionHandler("play", play);
      navigator.mediaSession.setActionHandler("pause", pause);
      navigator.mediaSession.setActionHandler("nexttrack", () => step(1));
      navigator.mediaSession.setActionHandler("previoustrack", () => step(-1));
    } catch (e) { /* ignore */ }
  }

  /* ------------------------------------------------------------------ file open */
  async function saveCurrent(kind) {
    if (!state.current) return;
    try {
      const result = await appRequest("save", { kind, id: state.current.id });
      if (result && result.path) toast("Saved " + result.path, "ok");
    } catch (e) {
      toast(e.message);
    }
  }

  async function openInApp() {
    if (state.busy) return;
    setBusy(true);
    showOverlay();
    el.sourceStatus.textContent = "CHOOSING PROJECT…";
    try {
      const song = await appRequest("open");
      hideOverlay();
      if (song) {
        addSong(song, true);
        logEvent("LOAD", (song.tdaw_name || "project") + " // project");
        el.sourceStatus.textContent = "PROJECT LOADED";
        el.footStatus.textContent = "PROJECT DECODED";
        toast('Loaded "' + song.title + '".', "ok");
      } else {
        el.sourceStatus.textContent = "DECK READY // SONG IN DECK";
      }
    } catch (e) {
      hideOverlay();
      toast(e.message);
      el.sourceStatus.textContent = "DECODE FAULT";
    } finally {
      setBusy(false);
    }
  }

  async function openFile(file) {
    if (!file) return;
    if (!/\.tdaw$/i.test(file.name)) { toast("The deck opens .tdaw projects."); return; }
    if (file.size > 8 * 1024 * 1024) { toast("That project is too big (8 MB max)."); return; }
    let text;
    try { text = await file.text(); } catch (e) { toast("Could not read that file."); return; }
    if (!text.trimStart().startsWith("tinydaw-project")) { toast("That isn't a tinydaw project."); return; }
    setBusy(true);
    showOverlay();
    el.sourceStatus.textContent = "DECODING PROJECT…";
    try {
      const song = await api("/api/load", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ name: file.name, text }),
      });
      hideOverlay();
      addSong(song, true);
      logEvent("LOAD", file.name + " // project");
      el.sourceStatus.textContent = "PROJECT LOADED";
      el.footStatus.textContent = "PROJECT DECODED";
      toast('Loaded "' + song.title + '".', "ok");
    } catch (e) {
      hideOverlay();
      toast(e.message);
      el.sourceStatus.textContent = "DECODE FAULT";
    } finally {
      setBusy(false);
      el.file.value = "";
    }
  }

  /* ------------------------------------------------------------------ canvas */
  function fitCanvas(c) {
    const dpr = Math.min(2, window.devicePixelRatio || 1);
    const r = c.getBoundingClientRect();
    const w = Math.max(1, Math.round(r.width * dpr));
    const h = Math.max(1, Math.round(r.height * dpr));
    if (c.width !== w || c.height !== h) { c.width = w; c.height = h; }
    return { w, h, dpr };
  }

  function drawWave(peaks, progress) {
    const c = el.wave;
    if (!c) return;
    const { w, h } = fitCanvas(c);
    const ctx = c.getContext("2d");
    ctx.clearRect(0, 0, w, h);
    const mid = h * 0.5;
    // grid
    ctx.strokeStyle = "rgba(110,247,255,0.10)";
    ctx.lineWidth = 1;
    for (let x = 0; x < w; x += w / 12) {
      ctx.beginPath();
      ctx.moveTo(x, 0);
      ctx.lineTo(x, h);
      ctx.stroke();
    }
    ctx.strokeStyle = "rgba(110,247,255,0.16)";
    ctx.beginPath(); ctx.moveTo(0, mid); ctx.lineTo(w, mid); ctx.stroke();

    const n = peaks && peaks.length ? peaks.length : 180;
    const bw = w / n;
    const playedTo = Math.max(0, Math.min(1, progress || 0)) * n;
    for (let i = 0; i < n; i++) {
      let v;
      if (peaks && peaks.length) {
        v = clamp(peaks[i] || 0, 0, 1);
      } else {
        const x = i / n;
        v = (0.08 + 0.55 * Math.pow(Math.sin(x * Math.PI), 1.7)) *
            (0.55 + 0.45 * Math.sin(x * 34 + performance.now() / 900));
        v = Math.abs(v) * 0.55;
      }
      const bh = Math.max(1.2, v * h * 0.44);
      const x = i * bw + Math.min(1.2, bw * 0.25);
      const played = peaks && i < playedTo;
      const grad = ctx.createLinearGradient(0, mid - bh, 0, mid + bh);
      if (played) {
        grad.addColorStop(0, "rgba(255,255,255,0.95)");
        grad.addColorStop(0.35, "rgba(110,247,255,0.95)");
        grad.addColorStop(0.7, "rgba(139,92,255,0.85)");
        grad.addColorStop(1, "rgba(255,69,216,0.85)");
      } else {
        grad.addColorStop(0, "rgba(110,247,255,0.50)");
        grad.addColorStop(0.5, "rgba(70,160,200,0.38)");
        grad.addColorStop(1, "rgba(110,247,255,0.50)");
      }
      ctx.fillStyle = grad;
      const bwid = Math.max(1, bw - Math.max(1.4, bw * 0.35));
      ctx.fillRect(x, mid - bh, bwid, bh * (i % 2 ? 1.65 : 1.0));
      if (i % 2) ctx.fillRect(x, mid - bh * 0.1, bwid, bh * 0.55);
    }
    // playhead
    if (peaks && peaks.length) {
      const px = clamp(progress || 0, 0, 1) * w;
      ctx.save();
      ctx.shadowColor = "rgba(255,255,255,0.9)";
      ctx.shadowBlur = 12;
      ctx.strokeStyle = "rgba(240,255,255,0.9)";
      ctx.lineWidth = Math.max(1, w / 900);
      ctx.beginPath(); ctx.moveTo(px, 3); ctx.lineTo(px, h - 3); ctx.stroke();
      ctx.restore();
    }
    // reflection
    const refl = ctx.createLinearGradient(0, mid, 0, h);
    refl.addColorStop(0, "rgba(110,247,255,0.08)");
    refl.addColorStop(1, "rgba(110,247,255,0)");
    ctx.fillStyle = refl;
    ctx.fillRect(0, mid, w, h - mid);
  }

  function syntheticLevel(seed, t) {
    if (!state.current || !state.playing) return 0;
    const dur = isFinite(audio.duration) && audio.duration > 0 ? audio.duration : (state.current.duration || 0);
    const p = dur > 0 ? clamp(audio.currentTime / dur, 0, 1) : 0;
    const peaks = state.current.peaks || [];
    let base = 0.35;
    if (peaks.length) base = peaks[Math.min(peaks.length - 1, Math.floor(p * peaks.length))] || 0;
    return clamp(0.05 + base * 0.62 * (0.55 + 0.45 * Math.abs(Math.sin(t * 3.1 + seed * 2.3))), 0, 1);
  }

  function drawSpectrum(t) {
    const c = el.spectrum;
    if (!c) return;
    const { w, h } = fitCanvas(c);
    const ctx = c.getContext("2d");
    ctx.clearRect(0, 0, w, h);
    const bars = 64;
    const gap = 2;
    const bw = w / bars;
    let values = new Array(bars).fill(0);
    if (state.analyser && state.playing) {
      state.analyser.getByteFrequencyData(state.bins);
      for (let i = 0; i < bars; i++) {
        const idx = Math.floor(Math.pow(i / bars, 1.7) * (state.bins.length * 0.65));
        values[i] = state.bins[idx] / 255;
      }
    } else if (IS_APP && state.playing && state.current) {
      for (let i = 0; i < bars; i++) {
        values[i] = syntheticLevel(i * 0.27, t + i * 0.035) *
          (0.55 + 0.45 * Math.abs(Math.sin(i * 0.9 + t * 2.1)));
      }
    } else {
      for (let i = 0; i < bars; i++) {
        values[i] = 0.07 + 0.30 * Math.abs(Math.sin(i * 0.7 + t * 0.8) * Math.cos(i * 0.21 - t * 0.4));
      }
    }
    for (let i = 0; i < bars; i++) {
      const v = clamp(values[i], 0, 1);
      const bh = Math.max(2, v * h * 0.92);
      const x = i * bw + gap / 2;
      const grad = ctx.createLinearGradient(0, h - bh, 0, h);
      grad.addColorStop(0, "rgba(255,255,255,0.85)");
      grad.addColorStop(0.25, "rgba(110,247,255,0.85)");
      grad.addColorStop(0.7, "rgba(139,92,255,0.6)");
      grad.addColorStop(1, "rgba(255,69,216,0.15)");
      ctx.fillStyle = grad;
      ctx.fillRect(x, h - bh, Math.max(1, bw - gap), bh);
    }
    ctx.fillStyle = "rgba(110,247,255,0.18)";
    ctx.fillRect(0, h - 1, w, 1);
  }

  function startSpace() {
    const c = el.space;
    if (!c) return;
    state.stars = Array.from({ length: 110 }, () => ({
      x: Math.random(), y: Math.random(), z: 0.2 + Math.random() * 0.8,
      p: Math.random() * Math.PI * 2,
    }));
  }

  function drawSpace(t) {
    const c = el.space;
    if (!c) return;
    const { w, h } = fitCanvas(c);
    const ctx = c.getContext("2d");
    ctx.clearRect(0, 0, w, h);
    // stars
    for (const s of state.stars) {
      const tw = 0.35 + 0.65 * (0.5 + 0.5 * Math.sin(t * (0.4 + s.z) + s.p));
      ctx.fillStyle = "rgba(190,245,255," + (0.10 + 0.42 * s.z * tw) + ")";
      const sz = s.z * 1.8;
      ctx.fillRect(s.x * w, s.y * h * 0.72, sz, sz);
    }
    // horizon and perspective grid
    const hy = h * 0.70;
    ctx.strokeStyle = "rgba(90,220,255,0.10)";
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.moveTo(0, hy); ctx.lineTo(w, hy); ctx.stroke();
    const shift = (t * 0.045) % 1;
    for (let i = 0; i < 16; i++) {
      const p = ((i / 16) + shift) % 1;
      const y = hy + Math.pow(p, 2.2) * (h - hy);
      ctx.strokeStyle = "rgba(90,220,255," + (0.03 + 0.10 * p) + ")";
      ctx.beginPath(); ctx.moveTo(0, y); ctx.lineTo(w, y); ctx.stroke();
    }
    for (let i = -16; i <= 16; i++) {
      const x = w / 2 + i * (w / 14);
      ctx.strokeStyle = "rgba(90,220,255,0.055)";
      ctx.beginPath(); ctx.moveTo(w / 2 + i * 8, hy); ctx.lineTo(x, h); ctx.stroke();
    }
    // a slow scanner
    const sy = (t * 34) % h;
    const sg = ctx.createLinearGradient(0, sy - 60, 0, sy + 10);
    sg.addColorStop(0, "rgba(110,247,255,0)");
    sg.addColorStop(1, "rgba(110,247,255,0.035)");
    ctx.fillStyle = sg;
    ctx.fillRect(0, sy - 60, w, 70);
  }

  function bandValue(lo, hi, seed, t) {
    if (state.analyser && state.playing && state.bins) {
      let sum = 0, n = 0;
      for (let i = lo; i < hi && i < state.bins.length; i++) { sum += state.bins[i]; n += 1; }
      return n ? (sum / n) / 255 : 0;
    }
    if (IS_APP && state.playing && state.current) return syntheticLevel(seed, t);
    return 0.10 + 0.34 * Math.abs(Math.sin(t * 1.15 + seed) * Math.cos(t * 0.41 + seed * 1.7));
  }

  function updateMeters(t) {
    if (!state.channels.length) return;
    const bands = [[0, 4], [1, 10], [4, 20], [12, 46], [26, 92], [0, 128]];
    let master = 0;
    state.channels.forEach((c, i) => {
      const v = clamp(bandValue(bands[i][0], bands[i][1], i * 1.9, t) * (i === 5 ? 1.15 : 1.7), 0, 1);
      c.bar.style.height = (3 + v * 94).toFixed(1) + "%";
      if (i === 5) master = v;
      if (t - state.lastMeterText > 0.16) {
        c.db.textContent = v > 0.0015 ? (20 * Math.log10(v)).toFixed(0) + " dB" : "−∞";
      }
    });
    if (t - state.lastMeterText > 0.16) {
      state.lastMeterText = t;
      el.telePeak.textContent = master > 0.0015 ? "PEAK " + (20 * Math.log10(master)).toFixed(1) + " dB" : "PEAK −∞ dB";
    }
  }

  function loop(ts) {
    const t = ts / 1000;
    // While a render is in flight the overlay is up; freeze the canvas and
    // meters so the worker thread gets the CPU instead of the animation.
    if (state.busy) { requestAnimationFrame(loop); return; }
    drawSpace(t);
    drawSpectrum(t);
    updateMeters(t);
    if (!state.current && t - state.lastIdleDraw > 1 / 18) {
      drawWave(null, 0);
      state.lastIdleDraw = t;
    }
    requestAnimationFrame(loop);
  }

  /* ------------------------------------------------------------------ wiring */
  function bindEvents() {
    el.generate.addEventListener("click", generate);
    el.dice.addEventListener("click", () => {
      el.seed.value = String(1 + Math.floor(Math.random() * 999999));
    });
    el.seed.addEventListener("keydown", (e) => { if (e.key === "Enter") generate(); });
    el.bpm.addEventListener("keydown", (e) => { if (e.key === "Enter") generate(); });
    el.key.addEventListener("keydown", (e) => { if (e.key === "Enter") generate(); });
    el.title.addEventListener("keydown", (e) => { if (e.key === "Enter") generate(); });

    el.play.addEventListener("click", toggle);
    el.stop.addEventListener("click", stop);
    el.next.addEventListener("click", () => step(1));
    el.prev.addEventListener("click", () => step(-1));
    el.open.addEventListener("click", () => {
      if (IS_APP) openInApp(); else el.file.click();
    });
    el.file.addEventListener("change", () => openFile(el.file.files && el.file.files[0]));
    el.clear.addEventListener("click", clearArchive);

    el.seek.addEventListener("input", () => {
      state.seeking = true;
      seekTo(Number(el.seek.value));
    });
    el.seek.addEventListener("change", () => { state.seeking = false; });
    el.seek.addEventListener("pointerup", () => { state.seeking = false; });

    el.volume.addEventListener("input", () => setVolume(el.volume.value));

    el.dlWav.addEventListener("click", (e) => {
      if (!state.current) { e.preventDefault(); return; }
      if (IS_APP) { e.preventDefault(); saveCurrent("wav"); }
    });
    el.dlTdaw.addEventListener("click", (e) => {
      if (!state.current) { e.preventDefault(); return; }
      if (IS_APP) { e.preventDefault(); saveCurrent("tdaw"); }
    });

    audio.addEventListener("play", () => setPlaying(true));
    audio.addEventListener("pause", () => setPlaying(false));
    audio.addEventListener("timeupdate", updateSeek);
    audio.addEventListener("loadedmetadata", updateSeek);
    audio.addEventListener("ended", () => {
      setPlaying(false);
      if (state.songs.length > 1) step(1);
      else { el.engine.textContent = "EJECT"; el.screenStatus.textContent = "END OF SIGNAL"; }
    });
    audio.addEventListener("error", () => {
      if (!state.current) return;
      setPlaying(false);
      el.screenStatus.textContent = "AUDIO FAULT";
      toast("The deck could not decode this render.");
    });

    document.addEventListener("keydown", (e) => {
      const tag = (e.target && e.target.tagName) || "";
      const typing = /INPUT|TEXTAREA|SELECT|BUTTON|A/.test(tag) || e.target.isContentEditable;
      if (typing) return;
      if (e.code === "Space") { e.preventDefault(); toggle(); }
      else if (e.key === "g" || e.key === "G") { e.preventDefault(); generate(); }
      else if (e.key === "ArrowRight") { e.preventDefault(); audio.currentTime = Math.min(audio.duration || 0, audio.currentTime + 5); }
      else if (e.key === "ArrowLeft") { e.preventDefault(); audio.currentTime = Math.max(0, audio.currentTime - 5); }
      else if (e.key === "m" || e.key === "M") { setVolume(audio.volume > 0 ? 0 : 0.85); }
    });

    window.addEventListener("resize", () => {
      drawWave(state.current ? state.current.peaks : null, state.current && audio.duration ? audio.currentTime / audio.duration : 0);
      drawSpectrum(performance.now() / 1000);
    });

    let vol = 0.85;
    try { const v = localStorage.getItem("tdaw-random-volume"); if (v != null) vol = Number(v); } catch (e) { /* ignore */ }
    setVolume(isFinite(vol) ? vol : 0.85);
  }

  init();
})();
