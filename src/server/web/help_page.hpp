#pragma once

#include <string_view>

namespace camfx {

// Interactive /help effect gallery, OBS URL generator, and live control dashboard.
inline constexpr std::string_view kHelpPageHtml = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>obs-cam-fx — Live GPU FX Studio &amp; OBS Help</title>
<style>
  :root {
    --bg: #0b0e14; --panel: #131924; --card: #182030;
    --border: #263248; --text: #e6edf7; --muted: #8ea0ba;
    --accent: #38bdf8; --accent2: #a855f7; --ok: #34d399;
  }
  * { box-sizing: border-box; }
  body {
    margin: 0; background: var(--bg); color: var(--text);
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif;
    line-height: 1.45;
  }
  header {
    padding: 16px 24px; border-bottom: 1px solid var(--border);
    display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between; gap: 12px;
    background: linear-gradient(90deg, #101624, #161d2e);
  }
  h1 { margin: 0; font-size: 20px; letter-spacing: 0.4px; }
  .badge {
    display: inline-block; padding: 3px 9px; border-radius: 999px;
    background: rgba(56, 189, 248, 0.14); color: var(--accent);
    border: 1px solid rgba(56, 189, 248, 0.3); font-size: 12px;
  }
  main { max-width: 1360px; margin: 0 auto; padding: 20px 24px 48px; }
  .studio {
    display: grid; grid-template-columns: minmax(320px, 1.4fr) minmax(300px, 1fr);
    gap: 20px; margin-bottom: 28px;
  }
  @media (max-width: 900px) { .studio { grid-template-columns: 1fr; } }
  .panel {
    background: var(--panel); border: 1px solid var(--border);
    border-radius: 12px; padding: 16px;
  }
  .preview-wrap {
    position: relative; background: #05070b; border-radius: 8px;
    overflow: hidden; aspect-ratio: 16 / 9; display: flex; align-items: center; justify-content: center;
  }
  #preview { width: 100%; height: 100%; object-fit: contain; display: block; }
  .stats-bar {
    margin-top: 10px; display: flex; flex-wrap: wrap; gap: 12px;
    font-size: 12px; color: var(--muted);
    font-family: ui-monospace, SFMono-Regular, Menlo, monospace;
  }
  .ctrl-row { margin-bottom: 12px; }
  .ctrl-row label {
    display: flex; justify-content: space-between; font-size: 13px; margin-bottom: 4px;
  }
  .ctrl-row input[type=range] { width: 100%; accent-color: var(--accent); }
  .btn-row { display: flex; flex-wrap: wrap; gap: 8px; margin-top: 10px; }
  button {
    background: var(--card); color: var(--text); border: 1px solid var(--border);
    border-radius: 7px; padding: 6px 11px; font-size: 12px; cursor: pointer;
  }
  button:hover { border-color: var(--accent); }
  button.active {
    background: rgba(56, 189, 248, 0.2); border-color: var(--accent); color: #fff;
  }
  .obs-url {
    margin-top: 12px; padding: 8px 10px; background: #0a0d14;
    border: 1px solid var(--border); border-radius: 6px;
    font-family: ui-monospace, SFMono-Regular, Menlo, monospace;
    font-size: 12px; word-break: break-all; color: var(--ok);
  }
  .cat-title {
    margin: 22px 0 10px; font-size: 14px; text-transform: uppercase;
    letter-spacing: 0.9px; color: var(--accent);
  }
  .grid {
    display: grid; grid-template-columns: repeat(auto-fill, minmax(230px, 1fr));
    gap: 12px;
  }
  .fx-card {
    background: var(--card); border: 1px solid var(--border); border-radius: 10px;
    padding: 12px; cursor: pointer; transition: border-color 0.15s, transform 0.12s;
  }
  .fx-card:hover { border-color: var(--accent); transform: translateY(-1px); }
  .fx-card.active {
    border-color: var(--accent);
    box-shadow: 0 0 0 1px rgba(56, 189, 248, 0.45);
  }
  .fx-card h3 { margin: 0 0 4px; font-size: 14px; }
  .fx-card .id {
    font-family: ui-monospace, SFMono-Regular, Menlo, monospace;
    font-size: 11px; color: var(--accent); margin-bottom: 6px;
  }
  .fx-card p { margin: 0; font-size: 12px; color: var(--muted); }
  .keys {
    margin-top: 24px; font-size: 13px; color: var(--muted);
  }
  code {
    background: #1a2335; padding: 2px 5px; border-radius: 4px; color: #dbeafe;
    font-family: ui-monospace, SFMono-Regular, Menlo, monospace; font-size: 12px;
  }
</style>
</head>
<body>
<header>
  <div>
    <h1>obs-cam-fx Studio</h1>
    <div style="font-size:12px;color:var(--muted)">25 real-time Vulkan GPU compute camera effects for OBS</div>
  </div>
  <div id="backend-badge" class="badge">Connecting...</div>
</header>
<main>
  <section class="studio">
    <div class="panel">
      <div class="preview-wrap"><img id="preview" src="/video" alt="Live camera preview"></div>
      <div class="stats-bar" id="stats-bar">Waiting for telemetry...</div>
    </div>
    <div class="panel">
      <div style="display:flex;justify-content:space-between;align-items:center;margin-bottom:10px">
        <strong id="active-title">Effect Controls</strong>
        <a id="open-cam" href="/camera" target="_blank" style="color:var(--accent);font-size:12px">Open OBS View</a>
      </div>
      <div class="ctrl-row">
        <label><span>Strength</span><span id="val-strength">1.00</span></label>
        <input id="sl-strength" type="range" min="0" max="1" step="0.01" value="1">
      </div>
      <div class="ctrl-row">
        <label><span id="lbl-p1">Param 1</span><span id="val-p1">0.50</span></label>
        <input id="sl-p1" type="range" min="0" max="1" step="0.01" value="0.5">
      </div>
      <div class="ctrl-row">
        <label><span id="lbl-p2">Param 2</span><span id="val-p2">0.50</span></label>
        <input id="sl-p2" type="range" min="0" max="1" step="0.01" value="0.5">
      </div>
      <div class="ctrl-row">
        <label><span id="lbl-p3">Param 3</span><span id="val-p3">0.50</span></label>
        <input id="sl-p3" type="range" min="0" max="1" step="0.01" value="0.5">
      </div>
      <div style="font-size:12px;color:var(--muted);margin-top:8px">Palette</div>
      <div class="btn-row" id="palette-btns"></div>
      <div class="btn-row">
        <button id="btn-fx">FX: ON</button>
        <button id="btn-mirror">Mirror: OFF</button>
        <button id="btn-reset">Reset State</button>
      </div>
      <div style="font-size:12px;color:var(--muted);margin-top:12px">OBS Browser Source URL</div>
      <div class="obs-url" id="obs-url">/camera/pixelize</div>
    </div>
  </section>

  <section id="gallery"></section>

  <section class="panel keys">
    <strong>Keyboard Shortcuts on <code>/camera/&lt;effect&gt;</code></strong> (OBS: right-click Browser Source &rarr; Interact):<br>
    <code>n</code> / <code>e</code> next effect &nbsp;&bull;&nbsp; <code>p</code> previous effect &nbsp;&bull;&nbsp;
    <code>1</code>-<code>4</code> palette &nbsp;&bull;&nbsp; <code>[</code> / <code>]</code> strength &nbsp;&bull;&nbsp;
    <code>-</code> / <code>=</code> param1 &nbsp;&bull;&nbsp; <code>m</code> mirror &nbsp;&bull;&nbsp;
    <code>o</code> bypass &nbsp;&bull;&nbsp; <code>r</code> reset temporal state &nbsp;&bull;&nbsp; <code>d</code> debug HUD
  </section>
</main>
<script>
(() => {
  const badge = document.getElementById('backend-badge');
  const statsBar = document.getElementById('stats-bar');
  const gallery = document.getElementById('gallery');
  const palBox = document.getElementById('palette-btns');
  const obsUrl = document.getElementById('obs-url');
  const openCam = document.getElementById('open-cam');
  const activeTitle = document.getElementById('active-title');
  const btnFx = document.getElementById('btn-fx');
  const btnMirror = document.getElementById('btn-mirror');
  const btnReset = document.getElementById('btn-reset');

  const sliders = {
    strength: document.getElementById('sl-strength'),
    param1: document.getElementById('sl-p1'),
    param2: document.getElementById('sl-p2'),
    param3: document.getElementById('sl-p3'),
  };
  const vals = {
    strength: document.getElementById('val-strength'),
    param1: document.getElementById('val-p1'),
    param2: document.getElementById('val-p2'),
    param3: document.getElementById('val-p3'),
  };
  const lbls = [
    document.getElementById('lbl-p1'),
    document.getElementById('lbl-p2'),
    document.getElementById('lbl-p3'),
  ];

  let effectMap = {};
  let state = { effect: 'pixelize', fx: true, strength: 1, param1: 0.5, param2: 0.5, param3: 0.5, palette: 0, mirror: false };
  let dragging = false;

  function postControl(obj) {
    const q = new URLSearchParams();
    for (const [k, v] of Object.entries(obj)) q.set(k, String(v));
    fetch('/api/control?' + q.toString(), { method: 'POST' }).catch(() => {});
  }

  function updateObsUrl() {
    const u = `${location.origin}/camera/${state.effect}?strength=${(+state.strength).toFixed(2)}&param1=${(+state.param1).toFixed(2)}&param2=${(+state.param2).toFixed(2)}&param3=${(+state.param3).toFixed(2)}&palette=${state.palette}`;
    obsUrl.textContent = u;
    openCam.href = u;
  }

  function renderControls() {
    const meta = effectMap[state.effect];
    activeTitle.textContent = meta ? `${meta.name} (${meta.id})` : state.effect;
    if (meta && meta.params) {
      for (let i = 0; i < 3; i++) lbls[i].textContent = meta.params[i]?.label || `Param ${i + 1}`;
    }
    if (!dragging) {
      for (const k of ['strength', 'param1', 'param2', 'param3']) {
        const v = Number(state[k] ?? 0.5);
        sliders[k].value = v;
        vals[k].textContent = v.toFixed(2);
      }
    }
    btnFx.textContent = 'FX: ' + (state.fx !== false ? 'ON' : 'BYPASS');
    btnFx.classList.toggle('active', state.fx !== false);
    btnMirror.textContent = 'Mirror: ' + (state.mirror ? 'ON' : 'OFF');
    btnMirror.classList.toggle('active', !!state.mirror);

    palBox.innerHTML = '';
    const pals = meta && meta.palettes ? meta.palettes : ['0', '1', '2', '3'];
    pals.forEach((name, idx) => {
      const b = document.createElement('button');
      b.textContent = `${idx + 1}: ${name}`;
      b.classList.toggle('active', Number(state.palette) === idx);
      b.onclick = () => postControl({ palette: idx });
      palBox.appendChild(b);
    });

    document.querySelectorAll('.fx-card').forEach(el => {
      el.classList.toggle('active', el.dataset.id === state.effect);
    });
    updateObsUrl();
  }

  for (const k of ['strength', 'param1', 'param2', 'param3']) {
    sliders[k].addEventListener('pointerdown', () => { dragging = true; });
    sliders[k].addEventListener('pointerup', () => { dragging = false; });
    sliders[k].addEventListener('input', () => {
      const v = Number(sliders[k].value);
      vals[k].textContent = v.toFixed(2);
      state[k] = v;
      postControl({ [k]: v.toFixed(2) });
      updateObsUrl();
    });
  }

  btnFx.onclick = () => postControl({ fx: state.fx !== false ? 0 : 1 });
  btnMirror.onclick = () => postControl({ mirror: state.mirror ? 0 : 1 });
  btnReset.onclick = () => postControl({ reset: 1 });

  async function loadStatus() {
    const r = await fetch('/api/status');
    const info = await r.json();
    badge.textContent = `${info.backend || 'Ready'} • v${info.version || ''}`;
    const byCat = new Map();
    for (const e of (info.effect_info || [])) {
      effectMap[e.id] = e;
      if (!byCat.has(e.category)) byCat.set(e.category, []);
      byCat.get(e.category).push(e);
    }
    gallery.innerHTML = '';
    for (const [cat, items] of byCat.entries()) {
      const h = document.createElement('div');
      h.className = 'cat-title';
      h.textContent = `${cat} (${items.length})`;
      gallery.appendChild(h);
      const grid = document.createElement('div');
      grid.className = 'grid';
      for (const e of items) {
        const card = document.createElement('div');
        card.className = 'fx-card';
        card.dataset.id = e.id;
        card.innerHTML = `<h3>${e.name}</h3><div class="id">/camera/${e.id}</div><p>${e.description}</p>`;
        card.onclick = () => postControl({ effect: e.id });
        grid.appendChild(card);
      }
      gallery.appendChild(grid);
    }
    renderControls();
  }

  const es = new EventSource('/api/events');
  es.onmessage = (ev) => {
    try {
      state = Object.assign(state, JSON.parse(ev.data));
      statsBar.textContent =
        `FPS: ${(state.fps || 0).toFixed(1)} | FX: ${(state.fx_ms || 0).toFixed(2)} ms | ` +
        `Encode: ${(state.encode_ms || 0).toFixed(2)} ms | Frames: ${state.frames || 0} | ` +
        `Backend: ${state.backend || '-'}`;
      renderControls();
    } catch (_) {}
  };

  loadStatus().catch(() => {});
})();
</script>
</body>
</html>
)HTML";

} // namespace camfx
