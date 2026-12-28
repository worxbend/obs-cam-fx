#pragma once

#include <string_view>

namespace camfx {

// OBS Browser Source camera page served at /, /camera, /camera.html, and /camera/<effect>.
// Supports URL params (?strength=&param1=&param2=&param3=&palette=&mirror=&fx=&fit=contain&flip=1&debug=1)
// and interactive keyboard shortcuts (n/p/e, 1-4, [/], -/=, m, o, r, d).
inline constexpr std::string_view kCameraPageHtml = R"HTML(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>obs-cam-fx</title>
<style>
  html, body {
    margin: 0; padding: 0; width: 100%; height: 100%;
    overflow: hidden; background: transparent;
    font-family: ui-monospace, SFMono-Regular, Menlo, Consolas, monospace;
  }
  #stage {
    position: fixed; inset: 0;
    display: flex; align-items: center; justify-content: center;
  }
  #feed {
    width: 100%; height: 100%;
    object-fit: cover; display: block;
    user-select: none; -webkit-user-drag: none;
  }
  #feed.contain { object-fit: contain; }
  #feed.flip { transform: scaleX(-1); }
  #hud {
    position: fixed; left: 12px; top: 12px;
    background: rgba(10, 12, 18, 0.78);
    color: #e6f1ff; border: 1px solid rgba(110, 190, 255, 0.35);
    border-radius: 8px; padding: 8px 12px;
    font-size: 12px; line-height: 1.45;
    backdrop-filter: blur(6px);
    pointer-events: none; display: none;
    max-width: 440px; white-space: pre-wrap;
  }
  #hud.visible { display: block; }
  #toast {
    position: fixed; right: 14px; bottom: 14px;
    background: rgba(10, 12, 18, 0.85); color: #7ef9ff;
    border: 1px solid rgba(126, 249, 255, 0.35);
    border-radius: 6px; padding: 6px 10px;
    font-size: 12px; opacity: 0; transition: opacity 0.2s;
    pointer-events: none;
  }
  #toast.show { opacity: 1; }
</style>
</head>
<body>
<div id="stage"><img id="feed" alt="obs-cam-fx live stream"></div>
<div id="hud"></div>
<div id="toast"></div>
<script>
(() => {
  const feed = document.getElementById('feed');
  const hud = document.getElementById('hud');
  const toast = document.getElementById('toast');
  const qs = new URLSearchParams(location.search);

  if (qs.get('fit') === 'contain') feed.classList.add('contain');
  if (qs.get('flip') === '1') feed.classList.add('flip');
  let showHud = qs.get('debug') === '1';
  hud.classList.toggle('visible', showHud);

  let effects = [];
  let effectMap = {};
  let serverInstance = null;
  let state = {
    effect: 'pixelize', fx: true, strength: 1.0,
    param1: 0.5, param2: 0.5, param3: 0.5, palette: 0, mirror: false,
    blink: false, blink_mode: 'subliminal', wink_left: 'ripple', wink_right: 'palette'
  };

  let toastTimer = null;
  function flash(msg) {
    toast.textContent = msg;
    toast.classList.add('show');
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => toast.classList.remove('show'), 1600);
  }

  function postControl(params) {
    const q = new URLSearchParams();
    for (const [k, v] of Object.entries(params)) {
      if (v !== undefined && v !== null) q.set(k, String(v));
    }
    if (![...q.keys()].length) return;
    fetch('/api/control?' + q.toString(), { method: 'POST' }).catch(() => {});
  }

  function buildUrlControl() {
    const ctrl = {};
    const m = location.pathname.match(/^\/camera\/([A-Za-z0-9_.-]+)$/);
    if (m) ctrl.effect = m[1];
    for (const key of ['effect', 'fx', 'strength', 'param1', 'param2', 'param3', 'palette', 'mirror',
                       'blink', 'blink_mode', 'wink_left', 'wink_right']) {
      if (qs.has(key)) ctrl[key] = qs.get(key);
    }
    return ctrl;
  }

  function applyUrlSettings() {
    const ctrl = buildUrlControl();
    if (Object.keys(ctrl).length) postControl(ctrl);
  }

  let streamPaused = false;
  function startFeed() {
    streamPaused = false;
    const ctrl = buildUrlControl();
    const vq = new URLSearchParams();
    for (const [k, v] of Object.entries(ctrl)) vq.set(k, String(v));
    vq.set('t', String(Date.now()));
    feed.src = '/video?' + vq.toString();
  }
  function stopFeed() {
    streamPaused = true;
    feed.removeAttribute('src');
  }

  function onVisibilityUpdate(visible) {
    if (visible) {
      applyUrlSettings();
      if (streamPaused || !feed.getAttribute('src')) startFeed();
    } else {
      stopFeed();
    }
  }

  function renderHud() {
    if (!showHud) return;
    const meta = effectMap[state.effect];
    const palName = meta && meta.palettes && meta.palettes[state.palette]
      ? meta.palettes[state.palette] : ('#' + state.palette);
    const lines = [
      `obs-cam-fx | ${state.backend || 'init'}`,
      `effect: ${state.effect}${state.fx === false ? ' [BYPASS]' : ''} | palette: ${state.palette} (${palName})`,
      `fps: ${(state.fps || 0).toFixed(1)} | fx: ${(state.fx_ms || 0).toFixed(2)} ms | enc: ${(state.encode_ms || 0).toFixed(2)} ms`,
      `str: ${(state.strength ?? 1).toFixed(2)} | p1: ${(state.param1 ?? 0.5).toFixed(2)} | p2: ${(state.param2 ?? 0.5).toFixed(2)} | p3: ${(state.param3 ?? 0.5).toFixed(2)} | mirror: ${state.mirror ? 1 : 0}`,
      `blink: ${state.blink ? ('ON (' + (state.blink_mode || 'subliminal') + ')') : 'OFF'} | L:${state.wink_left || 'ripple'} R:${state.wink_right || 'palette'}${state.blink ? (' | EAR ' + (state.ear_l || 0).toFixed(2) + '/' + (state.ear_r || 0).toFixed(2) + ' | B:' + (state.blinks || 0) + ' W:' + (state.winks_l || 0) + '/' + (state.winks_r || 0)) : ''}`,
      `keys: n/p/e effect | 1-4 palette | [/] str | -/= p1 | b blink | m mirror | o bypass | r reset | d hud`
    ];
    if (state.rejected_note) lines.push(`note: ${state.rejected_note}`);
    hud.textContent = lines.join('\n');
  }

  async function syncStatus() {
    try {
      const r = await fetch('/api/status');
      if (!r.ok) return;
      const info = await r.json();
      if (Array.isArray(info.effects)) effects = info.effects;
      if (Array.isArray(info.effect_info)) {
        effectMap = {};
        for (const e of info.effect_info) effectMap[e.id] = e;
      }
      if (info.instance && info.instance !== serverInstance) {
        serverInstance = info.instance;
        applyUrlSettings();
      }
      renderHud();
    } catch (_) {}
  }

  function connectEvents() {
    const es = new EventSource('/api/events');
    es.onmessage = (ev) => {
      try {
        state = Object.assign(state, JSON.parse(ev.data));
        renderHud();
      } catch (_) {}
    };
    es.onerror = () => {
      es.close();
      setTimeout(() => { syncStatus(); connectEvents(); }, 1500);
    };
  }

  feed.addEventListener('error', () => {
    if (!streamPaused) setTimeout(() => { if (!streamPaused) startFeed(); }, 1000);
  });

  document.addEventListener('visibilitychange', () => {
    onVisibilityUpdate(document.visibilityState !== 'hidden');
  });
  window.addEventListener('obsSourceActiveChanged', (ev) => {
    if (ev && ev.detail && typeof ev.detail.active === 'boolean') {
      onVisibilityUpdate(ev.detail.active);
    }
  });
  window.addEventListener('obsSourceVisibleChanged', (ev) => {
    if (ev && ev.detail && typeof ev.detail.visible === 'boolean') {
      onVisibilityUpdate(ev.detail.visible);
    }
  });

  function stepEffect(delta) {
    if (!effects.length) return;
    const idx = Math.max(0, effects.indexOf(state.effect));
    const next = effects[(idx + delta + effects.length) % effects.length];
    postControl({ effect: next });
    flash('Effect: ' + next);
  }

  window.addEventListener('keydown', (e) => {
    if (e.ctrlKey || e.metaKey || e.altKey) return;
    const k = e.key;
    if (k === 'n' || k === 'e') { stepEffect(1); }
    else if (k === 'p') { stepEffect(-1); }
    else if (k >= '1' && k <= '4') {
      const pal = parseInt(k, 10) - 1;
      postControl({ palette: pal });
      flash('Palette: ' + pal);
    } else if (k === '[') {
      const v = Math.max(0, Math.round(((state.strength ?? 1) - 0.1) * 100) / 100);
      postControl({ strength: v });
      flash('Strength: ' + v.toFixed(2));
    } else if (k === ']') {
      const v = Math.min(1, Math.round(((state.strength ?? 1) + 0.1) * 100) / 100);
      postControl({ strength: v });
      flash('Strength: ' + v.toFixed(2));
    } else if (k === '-') {
      const v = Math.max(0, Math.round(((state.param1 ?? 0.5) - 0.1) * 100) / 100);
      postControl({ param1: v });
      flash('Param1: ' + v.toFixed(2));
    } else if (k === '=') {
      const v = Math.min(1, Math.round(((state.param1 ?? 0.5) + 0.1) * 100) / 100);
      postControl({ param1: v });
      flash('Param1: ' + v.toFixed(2));
    } else if (k === 'b') {
      const modes = ['off', 'subliminal', 'swap', 'palette', 'glitch'];
      const cur = state.blink ? (state.blink_mode || 'subliminal') : 'off';
      const next = modes[(modes.indexOf(cur) + 1) % modes.length];
      if (next === 'off') {
        postControl({ blink: 0, blink_mode: 'off' });
        flash('Blink Trigger: OFF');
      } else {
        postControl({ blink: 1, blink_mode: next });
        flash('Blink Mode: ' + next);
      }
    } else if (k === 'm') {
      const m = !state.mirror;
      postControl({ mirror: m ? 1 : 0 });
      flash('Mirror: ' + (m ? 'ON' : 'OFF'));
    } else if (k === 'o') {
      const on = !(state.fx !== false);
      postControl({ fx: on ? 1 : 0 });
      flash('FX: ' + (on ? 'ON' : 'BYPASS'));
    } else if (k === 'r') {
      postControl({ reset: 1 });
      flash('State Reset');
    } else if (k === 'd') {
      showHud = !showHud;
      hud.classList.toggle('visible', showHud);
      renderHud();
    }
  });

  if (document.visibilityState !== 'hidden') {
    applyUrlSettings();
    startFeed();
  } else {
    streamPaused = true;
  }
  syncStatus();
  connectEvents();
})();
</script>
</body>
</html>
)HTML";

} // namespace camfx
