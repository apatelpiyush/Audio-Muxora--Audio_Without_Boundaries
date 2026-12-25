(() => {
  const $ = (id) => document.getElementById(id);
  const bridge = window.AndroidBridge || null;

  let latestState = null;
  let draggingKey = null;
  let toastTimer = null;
  let currentPage = "home";

  const ICONS = {
    bluetooth: `<svg viewBox="0 0 24 24" width="18" height="18" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="m7 7 10 10-5 5V2l5 5L7 17"/></svg>`,
    usb: `<svg viewBox="0 0 24 24" width="18" height="18" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><rect x="6" y="3" width="12" height="14" rx="2"/><path d="M9 17v4M15 17v4M10 8h4"/></svg>`,
    hdmi: `<svg viewBox="0 0 24 24" width="18" height="18" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><rect x="2" y="4" width="20" height="13" rx="2"/><path d="M8 21h8M12 17v4"/></svg>`,
    wired: `<svg viewBox="0 0 24 24" width="18" height="18" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M3 18v-6a9 9 0 0 1 18 0v6"/><path d="M21 19a2 2 0 0 1-2 2h-1a2 2 0 0 1-2-2v-3a2 2 0 0 1 2-2h3zM3 19a2 2 0 0 0 2 2h1a2 2 0 0 0 2-2v-3a2 2 0 0 0-2-2H3z"/></svg>`,
    speaker: `<svg viewBox="0 0 24 24" width="18" height="18" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><rect x="5" y="3" width="14" height="18"/><circle cx="12" cy="14" r="3.5"/><circle cx="12" cy="7" r="1"/></svg>`,
  };

  function showToast(msg) {
    const el = $("toast");
    el.textContent = msg;
    el.classList.remove("hidden");
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => el.classList.add("hidden"), 2200);
  }

  /* Left Slide-In Drawer Navigation */
  function setDrawerOpen(open) {
    $("nav-drawer").classList.toggle("open", open);
    $("drawer-scrim").classList.toggle("hidden", !open);
  }

  function showPage(page) {
    currentPage = page;
    $("page-home").classList.toggle("hidden", page !== "home");
    $("page-guide").classList.toggle("hidden", page !== "guide");
    for (const item of document.querySelectorAll(".nav-item")) {
      item.classList.toggle("active", item.dataset.page === page);
    }
    setDrawerOpen(false);
    window.scrollTo({ top: 0, behavior: "smooth" });
  }

  window.__handleAndroidBack = () => {
    if ($("nav-drawer").classList.contains("open")) {
      setDrawerOpen(false);
      return true;
    }
    if (currentPage !== "home") {
      showPage("home");
      return true;
    }
    return false;
  };

  $("menu-btn").addEventListener("click", () => setDrawerOpen(true));
  $("drawer-close-btn").addEventListener("click", () => setDrawerOpen(false));
  $("drawer-scrim").addEventListener("click", () => setDrawerOpen(false));

  for (const item of document.querySelectorAll(".nav-item")) {
    item.addEventListener("click", () => showPage(item.dataset.page));
  }
  for (const btn of document.querySelectorAll(".js-go-home")) {
    btn.addEventListener("click", () => showPage("home"));
  }

  /* Buy Me a Coffee / UPI Actions */
  for (const btn of document.querySelectorAll(".js-upi-pay")) {
    btn.addEventListener("click", () => {
      if (bridge) {
        bridge.openUpiPay();
      } else {
        window.location.href = "upi://pay?pa=apatelpiyush-2@oksbi&pn=Piyush%20A%20Patel&tn=Audio-Muxora%20Coffee&cu=INR";
      }
    });
  }
  for (const btn of document.querySelectorAll(".js-upi-copy")) {
    btn.addEventListener("click", () => {
      if (bridge) {
        bridge.copyUpiId();
      } else if (navigator.clipboard) {
        navigator.clipboard.writeText("apatelpiyush-2@oksbi");
        showToast("Copied: apatelpiyush-2@oksbi");
      }
    });
  }

  /* Red Exit Button */
  $("exit-btn").addEventListener("click", () => {
    if (bridge) {
      bridge.exitApp();
    } else {
      showToast("Exit only works inside the Android app");
    }
  });

  function levelPct(v) {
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
        btn.addEventListener("click", () => {
          if (bridge) render(JSON.parse(bridge.setPreset(p.key)));
          showToast(`Latency mode: ${p.label}`);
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
        <div class="dev-icon">${ICONS[dev.kind] || ICONS.speaker}</div>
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
          <button class="mute-btn" aria-label="Mute">
            <svg viewBox="0 0 24 24" width="14" height="14" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round">
              <path d="M11 5 6 9H2v6h4l5 4V5z"/><path d="M15.5 8.5a5 5 0 0 1 0 7"/>
            </svg>
          </button>
          <span class="ctrl-label">Vol</span>
          <input type="range" class="vol-slider" min="0" max="150" step="1" />
          <span class="val-readout vol-val">100%</span>
        </div>
        <div class="ctrl-row">
          <span class="ctrl-label" style="margin-left:38px">Delay</span>
          <input type="range" class="delay-slider" min="0" max="500" step="1" />
          <span class="val-readout delay-val">0 ms</span>
        </div>
        <div class="delay-footer">
          <div class="nudge-group">
            <button class="nudge-btn" data-delta="-5">-5</button>
            <button class="nudge-btn" data-delta="-1">-1</button>
            <button class="nudge-btn" data-delta="1">+1</button>
            <button class="nudge-btn" data-delta="5">+5</button>
          </div>
        </div>
      </div>
    `;

    const toggle = card.querySelector(".dev-toggle");
    toggle.addEventListener("change", () => {
      if (bridge) render(JSON.parse(bridge.setDeviceEnabled(dev.name, toggle.checked)));
    });

    const muteBtn = card.querySelector(".mute-btn");
    muteBtn.addEventListener("click", () => {
      const nextMuted = !muteBtn.classList.contains("muted");
      muteBtn.classList.toggle("muted", nextMuted);
      if (bridge) bridge.setDeviceMute(dev.name, nextMuted);
    });

    const volSlider = card.querySelector(".vol-slider");
    const volVal = card.querySelector(".vol-val");
    volSlider.addEventListener("pointerdown", () => { draggingKey = `vol:${dev.name}`; });
    volSlider.addEventListener("pointerup", () => { draggingKey = null; });
    volSlider.addEventListener("pointercancel", () => { draggingKey = null; });
    volSlider.addEventListener("input", () => {
      const pct = Number(volSlider.value);
      volVal.textContent = `${pct}%`;
      if (bridge) bridge.setDeviceVolume(dev.name, pct / 100);
    });

    const delaySlider = card.querySelector(".delay-slider");
    const delayVal = card.querySelector(".delay-val");
    delaySlider.addEventListener("pointerdown", () => { draggingKey = `delay:${dev.name}`; });
    delaySlider.addEventListener("pointerup", () => { draggingKey = null; });
    delaySlider.addEventListener("pointercancel", () => { draggingKey = null; });
    delaySlider.addEventListener("input", () => {
      const ms = Number(delaySlider.value);
      delayVal.textContent = `${ms} ms`;
      if (bridge) bridge.setDeviceDelay(dev.name, ms);
    });

    for (const nbtn of card.querySelectorAll(".nudge-btn")) {
      nbtn.addEventListener("click", () => {
        const delta = Number(nbtn.dataset.delta);
        const ms = Math.max(0, Math.min(500, Number(delaySlider.value) + delta));
        delaySlider.value = ms;
        delayVal.textContent = `${ms} ms`;
        if (bridge) bridge.setDeviceDelay(dev.name, ms);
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
    if (dev.standby) {
      addChip("OS limit (1 active A2DP)", "chip-off");
    } else if (dev.direct_primary) {
      addChip("Direct (echo prevented)", "chip-live");
    } else if (dev.streaming) {
      if (dev.redirected) addChip(dev.routed_to ? `Routed → ${dev.routed_to}` : "OS redirected", "chip-bt");
      else addChip(`Live (+${dev.delay_ms} ms)`, "chip-live");
    }

    const toggle = card.querySelector(".dev-toggle");
    toggle.disabled = Boolean(dev.standby);
    if (toggle.checked !== dev.enabled) toggle.checked = dev.enabled;
    card.querySelector(".dev-controls").classList.toggle("disabled", !dev.enabled || Boolean(dev.standby));

    card.querySelector(".mute-btn").classList.toggle("muted", dev.muted);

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
    const alert = $("alert-banner");
    if (state.message && state.message.startsWith("Note:")) {
      alert.textContent = state.message;
      alert.classList.remove("hidden");
    } else if (!state.available) {
      alert.textContent = state.message || "Audio service unavailable";
      alert.classList.remove("hidden");
    } else {
      alert.classList.add("hidden");
    }

    const masterBtn = $("master-toggle");
    masterBtn.classList.toggle("active", state.active);
    masterBtn.setAttribute("aria-pressed", String(state.active));
    $("master-toggle-label").textContent = state.active ? "Stop Muxing" : "Start Muxing";
    $("master-subtitle").textContent = state.active && !state.message.startsWith("Note:")
      ? state.message
      : "Play phone audio across your connected outputs together.";

    const caps = state.capabilities || {};
    const setCap = (id, ok, yesText, noText) => {
      const el = $(id);
      if (!el) return;
      el.textContent = ok ? yesText : noText;
      el.className = `chip ${ok ? "chip-ok" : "chip-off"}`;
    };
    setCap("cap-le-audio", Boolean(caps.le_audio), "Supported", "Not on hardware");
    setCap("cap-auracast", Boolean(caps.auracast), "Supported", "Not on hardware");

    const hasBroadcast = Boolean(caps.le_audio || caps.auracast);
    const auracastBtn = $("open-auracast-btn");
    if (auracastBtn) {
      auracastBtn.disabled = !hasBroadcast;
      auracastBtn.style.opacity = hasBroadcast ? "1" : "0.42";
      auracastBtn.textContent = hasBroadcast ? "Audio Sharing" : "No Auracast";
    }
    const capSummary = $("cap-summary");
    if (capSummary) {
      capSummary.textContent = hasBroadcast
        ? "This phone supports LE Audio / Auracast! Tap Audio Sharing to broadcast to unlimited compatible earbuds."
        : "This phone does not have LE Audio / Auracast hardware. Audio-Muxora automatically uses the maximum outputs your phone allows (e.g. Bluetooth + Wired + Speaker).";
    }

    const t = state.telemetry || {};
    $("meter-l").style.width = `${levelPct(t.rms_l || 0)}%`;
    $("meter-r").style.width = `${levelPct(t.rms_r || 0)}%`;
    $("peak-l").style.left = `${levelPct(t.peak_l || 0)}%`;
    $("peak-r").style.left = `${levelPct(t.peak_r || 0)}%`;
    $("stat-rate").textContent = `${Math.round((t.sample_rate || 48000) / 1000)} kHz`;
    $("stat-block").textContent = `${t.block_frames || 512} f`;
    $("stat-frames").textContent = fmtFrames(t.frames_processed || 0);
    $("stat-dropped").textContent = String(t.dropped_blocks || 0);

    renderPresets(state);

    const list = $("device-list");
    const devices = state.devices || [];
    $("device-count").textContent = `${devices.length} device${devices.length === 1 ? "" : "s"}`;
    $("empty-state").classList.toggle("hidden", devices.length > 0);

    const alive = new Set(devices.map((d) => d.name));
    for (const child of Array.from(list.children)) {
      if (!alive.has(child.dataset.name)) child.remove();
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

  function poll() {
    if (!bridge) return;
    try {
      render(JSON.parse(bridge.getState()));
    } catch {
      // ignore transient poll error
    }
  }

  $("master-toggle").addEventListener("click", () => {
    if (!bridge) return;
    if (latestState && latestState.active) {
      bridge.stopMuxing();
      showToast("Muxing stopped");
      poll();
    } else {
      bridge.startMuxing();
    }
  });

  $("refresh-btn").addEventListener("click", () => {
    if (bridge) render(JSON.parse(bridge.refreshDevices()));
    showToast("Refreshed audio outputs");
  });

  $("select-all-btn").addEventListener("click", () => {
    if (bridge) render(JSON.parse(bridge.selectAll()));
    showToast("Selected all outputs");
  });

  $("auto-align-btn").addEventListener("click", () => {
    if (!bridge) return;
    const delays = JSON.parse(bridge.autoAlign());
    const vals = Object.values(delays);
    if (!vals.length) {
      showToast("Enable devices first");
      return;
    }
    const maxD = Math.max(...vals);
    poll();
    showToast(maxD === 0 ? "Already aligned (0 ms)" : `Auto-aligned (up to +${maxD} ms)`);
  });

  $("ping-btn").addEventListener("click", () => {
    if (bridge) bridge.playSyncPing();
    showToast("Sync ping played");
  });

  $("open-auracast-btn").addEventListener("click", () => {
    if (bridge) bridge.openAudioSharingSettings();
  });

  $("open-bt-btn").addEventListener("click", () => {
    if (bridge) bridge.openBluetoothSettings();
  });

  poll();
  setInterval(poll, 180);
})();
