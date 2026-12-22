(() => {
  const $ = (id) => document.getElementById(id);

  let latestState = null;
  let draggingKey = null;
  let toastTimer = null;

  const ICONS = {
    bluetooth: `<svg viewBox="0 0 24 24" width="20" height="20" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="m7 7 10 10-5 5V2l5 5L7 17"/></svg>`,
    usb: `<svg viewBox="0 0 24 24" width="20" height="20" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><rect x="6" y="3" width="12" height="14" rx="2"/><path d="M9 17v4M15 17v4M10 8h4"/></svg>`,
    hdmi: `<svg viewBox="0 0 24 24" width="20" height="20" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><rect x="2" y="4" width="20" height="13" rx="2"/><path d="M8 21h8M12 17v4"/></svg>`,
    wired: `<svg viewBox="0 0 24 24" width="20" height="20" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><rect x="5" y="3" width="14" height="18" rx="2"/><circle cx="12" cy="14" r="3.5"/><circle cx="12" cy="7" r="1"/></svg>`,
    unknown: `<svg viewBox="0 0 24 24" width="20" height="20" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M11 5 6 9H2v6h4l5 4V5z"/><path d="M15.5 8.5a5 5 0 0 1 0 7M19 5a10 10 0 0 1 0 14"/></svg>`,
  };

  function showToast(msg) {
    const el = $("toast");
    el.textContent = msg;
    el.classList.remove("hidden");
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => el.classList.add("hidden"), 2200);
  }

  async function api(path, method = "POST", body = null) {
    const opts = { method, headers: {} };
    if (body !== null) {
      opts.headers["Content-Type"] = "application/json";
      opts.body = JSON.stringify(body);
    }
    const res = await fetch(path, opts);
    const data = await res.json();
    if (!res.ok) throw new Error(data.error || `HTTP ${res.status}`);
    return data;
  }

  function levelPct(v) {
    // Soft perceptual curve for meter bars
    return Math.min(100, Math.round(Math.pow(Math.max(0, v), 0.55) * 100));
  }

  function fmtFrames(n) {
    if (n >= 1_000_000) return `${(n / 1_000_000).toFixed(2)}M`;
    if (n >= 1_000) return `${(n / 1_000).toFixed(1)}k`;
    return String(n);
  }

  function renderPresets(state) {
    const group = $("preset-group");
    if (group.childElementCount === 0 && state.presets) {
      for (const p of state.presets) {
        const btn = document.createElement("button");
        btn.className = "seg-btn";
        btn.dataset.key = p.key;
        btn.textContent = p.label;
        btn.title = p.description;
        btn.addEventListener("click", async () => {
          try {
            const next = await api("/api/preset", "POST", { preset: p.key });
            render(next);
            showToast(`Latency mode: ${p.label}`);
          } catch (err) {
            showToast(err.message);
          }
        });
        group.appendChild(btn);
      }
    }
    for (const btn of group.querySelectorAll(".seg-btn")) {
      btn.classList.toggle("active", btn.dataset.key === state.preset);
    }
  }

  function buildDeviceCard(dev) {
    const card = document.createElement("article");
    card.className = "device-card";
    card.dataset.name = dev.name;

    card.innerHTML = `
      <div class="device-head">
        <div class="dev-icon">${ICONS[dev.kind] || ICONS.unknown}</div>
        <div class="dev-meta">
          <div class="dev-title"></div>
          <div class="dev-badges"></div>
        </div>
        <label class="switch" title="Include this device">
          <input type="checkbox" class="dev-toggle" />
          <span class="slider-pill"></span>
        </label>
      </div>
      <div class="dev-controls">
        <div class="ctrl-row">
          <button class="mute-btn" title="Mute device" aria-label="Mute">
            <svg viewBox="0 0 24 24" width="15" height="15" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round">
              <path d="M11 5 6 9H2v6h4l5 4V5z"/><path class="wave" d="M15.5 8.5a5 5 0 0 1 0 7"/>
            </svg>
          </button>
          <span class="ctrl-label">Volume</span>
          <input type="range" class="vol-slider" min="0" max="150" step="1" />
          <span class="val-readout vol-val">100%</span>
        </div>
        <div class="ctrl-row">
          <span class="ctrl-label" style="margin-left:40px">Delay</span>
          <input type="range" class="delay-slider" min="0" max="500" step="1" />
          <div class="nudge-group">
            <button class="nudge-btn" data-delta="-5">-5</button>
            <button class="nudge-btn" data-delta="-1">-1</button>
            <button class="nudge-btn" data-delta="1">+1</button>
            <button class="nudge-btn" data-delta="5">+5</button>
          </div>
          <span class="val-readout delay-val">0 ms</span>
        </div>
      </div>
    `;

    const toggle = card.querySelector(".dev-toggle");
    toggle.addEventListener("change", async () => {
      try {
        const next = await api("/api/device/toggle", "POST", { name: dev.name, enabled: toggle.checked });
        render(next);
      } catch (err) {
        showToast(err.message);
      }
    });

    const muteBtn = card.querySelector(".mute-btn");
    muteBtn.addEventListener("click", async () => {
      const nextMuted = !muteBtn.classList.contains("muted");
      muteBtn.classList.toggle("muted", nextMuted);
      await api("/api/device/mute", "POST", { name: dev.name, muted: nextMuted });
    });

    const volSlider = card.querySelector(".vol-slider");
    const volVal = card.querySelector(".vol-val");
    volSlider.addEventListener("pointerdown", () => { draggingKey = `vol:${dev.name}`; });
    volSlider.addEventListener("pointerup", () => { draggingKey = null; });
    volSlider.addEventListener("input", () => {
      const pct = Number(volSlider.value);
      volVal.textContent = `${pct}%`;
      api("/api/device/volume", "POST", { name: dev.name, volume: pct / 100 });
    });

    const delaySlider = card.querySelector(".delay-slider");
    const delayVal = card.querySelector(".delay-val");
    delaySlider.addEventListener("pointerdown", () => { draggingKey = `delay:${dev.name}`; });
    delaySlider.addEventListener("pointerup", () => { draggingKey = null; });
    delaySlider.addEventListener("input", () => {
      const ms = Number(delaySlider.value);
      delayVal.textContent = `${ms} ms`;
      // Instant live update inside C++ DSP — no stream restart!
      api("/api/device/delay", "POST", { name: dev.name, delay_ms: ms });
    });

    for (const nbtn of card.querySelectorAll(".nudge-btn")) {
      nbtn.addEventListener("click", () => {
        const delta = Number(nbtn.dataset.delta);
        const ms = Math.max(0, Math.min(500, Number(delaySlider.value) + delta));
        delaySlider.value = ms;
        delayVal.textContent = `${ms} ms`;
        api("/api/device/delay", "POST", { name: dev.name, delay_ms: ms });
      });
    }

    return card;
  }

  function updateDeviceCard(card, dev) {
    card.classList.toggle("enabled", dev.enabled);
    card.querySelector(".dev-title").textContent = dev.description;

    const badges = card.querySelector(".dev-badges");
    badges.innerHTML = "";
    const addChip = (text, cls = "") => {
      const span = document.createElement("span");
      span.className = `chip ${cls}`.trim();
      span.textContent = text;
      badges.appendChild(span);
    };
    addChip(dev.badge, dev.kind === "bluetooth" ? "chip-bt" : "");
    addChip(`Est. ~${dev.estimated_latency_ms} ms`);
    if (dev.streaming) addChip(`Live (+${dev.delay_ms} ms)`, "chip-live");
    else if (dev.is_default) addChip("System Default");
    if (dev.dropped_blocks > 0) addChip(`Drop: ${dev.dropped_blocks}`);

    const toggle = card.querySelector(".dev-toggle");
    if (toggle.checked !== dev.enabled) toggle.checked = dev.enabled;

    card.querySelector(".dev-controls").classList.toggle("disabled", !dev.enabled);

    const muteBtn = card.querySelector(".mute-btn");
    muteBtn.classList.toggle("muted", dev.muted);

    if (draggingKey !== `vol:${dev.name}`) {
      const pct = Math.round(dev.volume * 100);
      card.querySelector(".vol-slider").value = pct;
      card.querySelector(".vol-val").textContent = `${pct}%`;
    }
    if (draggingKey !== `delay:${dev.name}`) {
      card.querySelector(".delay-slider").value = dev.delay_ms;
      card.querySelector(".delay-val").textContent = `${dev.delay_ms} ms`;
    }
  }

  function render(state) {
    latestState = state;
    const pill = $("status-pill");
    const statusText = $("status-text");
    const alert = $("alert-banner");

    if (!state.available) {
      pill.className = "pill pill-offline";
      statusText.textContent = "PipeWire Offline";
      alert.textContent = `PipeWire unavailable: ${state.message}. Run this binary inside your Ubuntu desktop session to route live audio.`;
      alert.classList.remove("hidden");
    } else if (state.active) {
      pill.className = "pill pill-live";
      statusText.textContent = "Engine Live";
      alert.classList.add("hidden");
    } else {
      pill.className = "pill pill-idle";
      statusText.textContent = "Ready";
      alert.classList.add("hidden");
    }

    const masterBtn = $("master-toggle");
    masterBtn.classList.toggle("active", state.active);
    masterBtn.setAttribute("aria-pressed", String(state.active));
    masterBtn.disabled = !state.available && !state.active;
    $("master-toggle-label").textContent = state.active ? "Stop Engine" : "Start Engine";

    // Meter + telemetry
    const t = state.telemetry || {};
    $("meter-l").style.width = `${levelPct(t.rms_l || 0)}%`;
    $("meter-r").style.width = `${levelPct(t.rms_r || 0)}%`;
    $("peak-l").style.left = `${levelPct(t.peak_l || 0)}%`;
    $("peak-r").style.left = `${levelPct(t.peak_r || 0)}%`;
    $("stat-rate").textContent = `${Math.round((t.sample_rate || 48000) / 1000)} kHz · f32`;
    $("stat-block").textContent = `${t.block_frames || 256} f`;
    $("stat-frames").textContent = fmtFrames(t.frames_processed || 0);
    $("stat-underruns").textContent = String(t.underruns || 0);
    $("stat-dropped").textContent = String(t.dropped_blocks || 0);

    renderPresets(state);

    // Devices reconciliation
    const list = $("device-list");
    const devices = state.devices || [];
    $("device-count").textContent = `${devices.length} device${devices.length === 1 ? "" : "s"}`;
    $("empty-state").classList.toggle("hidden", devices.length > 0);

    const alive = new Set(devices.map((d) => d.name));
    for (const card of Array.from(list.children)) {
      if (!alive.has(card.dataset.name)) card.remove();
    }
    const existing = new Map(Array.from(list.children).map((c) => [c.dataset.name, c]));
    for (const dev of devices) {
      let card = existing.get(dev.name);
      if (!card) {
        card = buildDeviceCard(dev);
        list.appendChild(card);
      }
      updateDeviceCard(card, dev);
    }
  }

  async function poll() {
    try {
      const state = await api("/api/state", "GET");
      render(state);
    } catch {
      $("status-pill").className = "pill pill-offline";
      $("status-text").textContent = "Disconnected";
    }
  }

  $("master-toggle").addEventListener("click", async () => {
    try {
      const endpoint = latestState && latestState.active ? "/api/stop" : "/api/start";
      const next = await api(endpoint, "POST");
      render(next);
      showToast(next.active ? "C++ DSP engine streaming" : "Stopped — default output restored");
    } catch (err) {
      showToast(err.message);
    }
  });

  $("refresh-btn").addEventListener("click", async () => {
    try {
      render(await api("/api/refresh", "POST"));
      showToast("Refreshed audio outputs");
    } catch (err) {
      showToast(err.message);
    }
  });

  $("select-all-btn").addEventListener("click", async () => {
    render(await api("/api/select-all", "POST"));
    showToast("Selected all connected outputs");
  });

  $("auto-align-btn").addEventListener("click", async () => {
    try {
      const res = await api("/api/auto-align", "POST");
      const count = Object.keys(res.delays || {}).length;
      await poll();
      showToast(count ? `Auto-aligned ${count} device(s)` : "Enable devices first");
    } catch (err) {
      showToast(err.message);
    }
  });

  $("ping-btn").addEventListener("click", async () => {
    await api("/api/ping", "POST");
    showToast("Sync ping injected into DSP bus");
  });

  poll();
  setInterval(poll, 160);
})();
