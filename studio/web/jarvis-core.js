/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — JARVIS Visual Core: núcleo neural de partículas, átomos, órbitas, conexiones y ondas.
// Canvas 2D con mezcla aditiva (acelerado por la GPU del navegador). Sin dependencias.
// El movimiento sale de datos reales del agente: nivel del micrófono, nivel de la voz que suena,
// herramientas en curso y eventos (alerta, error). En reposo solo hay una deriva suave y determinista.
(function () {
  'use strict';
  const TAU = Math.PI * 2;
  const clamp = (v, a, b) => (v < a ? a : v > b ? b : v);
  const lerp = (a, b, t) => a + (b - a) * t;
  const ease = (cur, target, rate, dt) => cur + (target - cur) * (1 - Math.exp(-rate * dt));

  // perfiles visuales
  const PROFILES = {
    minimal: { n: 220, orbits: 1, electrons: 1, links: 0, glow: 0.7, wave: 0.7, hue: 212, size: 1.5, trail: 0, vignette: 0 },
    neural: { n: 700, orbits: 2, electrons: 2, links: 0.9, glow: 1.0, wave: 0.85, hue: 225, size: 1.25, trail: 0, vignette: 0 },
    atomic: { n: 380, orbits: 3, electrons: 3, links: 0.3, glow: 1.0, wave: 0.8, hue: 200, size: 1.4, trail: 0, vignette: 0 },
    energy: { n: 560, orbits: 3, electrons: 2, links: 0.5, glow: 1.15, wave: 1.1, hue: 255, size: 1.3, trail: 0.16, vignette: 0 },
    cinema: { n: 900, orbits: 2, electrons: 2, links: 0.7, glow: 1.1, wave: 0.9, hue: 232, size: 1.1, trail: 0.08, vignette: 1 },
  };
  // color por estado (tono, saturación, brillo de partículas, velocidad de giro)
  const STATES = {
    idle: { hue: 0, sat: 72, light: 62, spin: 0.10, glow: 0.55, label: 'Inactivo' },
    listening: { hue: -18, sat: 85, light: 66, spin: 0.16, glow: 0.8, label: 'Escuchando' },
    analyzing: { hue: 25, sat: 80, light: 66, spin: 0.55, glow: 0.85, label: 'Analizando' },
    speaking: { hue: 45, sat: 85, light: 70, spin: 0.22, glow: 1.0, label: 'Hablando' },
    executing: { hue: -35, sat: 90, light: 66, spin: 0.4, glow: 0.95, label: 'Ejecutando' },
    alert: { hue: null, fixedHue: 32, sat: 95, light: 62, spin: 0.3, glow: 1.1, label: 'Alerta' },
    error: { hue: null, fixedHue: 356, sat: 45, light: 50, spin: 0.04, glow: 0.4, label: 'Sin conexión / error' },
  };

  function fib(n) {
    const pts = [];
    const ga = Math.PI * (3 - Math.sqrt(5));
    for (let i = 0; i < n; i++) {
      const y = 1 - (i / (n - 1)) * 2, r = Math.sqrt(1 - y * y), th = ga * i;
      pts.push([Math.cos(th) * r, y, Math.sin(th) * r]);
    }
    return pts;
  }
  // formación de «análisis»: toroide (las partículas se reorganizan y se conectan)
  function torus(n) {
    const pts = [], R = 0.78, r = 0.3, rings = Math.max(6, Math.round(Math.sqrt(n / 3)));
    const per = Math.ceil(n / rings);
    for (let i = 0; i < n; i++) {
      const a = ((i % per) / per) * TAU, b = (Math.floor(i / per) / rings) * TAU;
      pts.push([(R + r * Math.cos(b)) * Math.cos(a), r * Math.sin(b), (R + r * Math.cos(b)) * Math.sin(a)]);
    }
    return pts;
  }
  function hash(i) { const x = Math.sin(i * 127.1 + 311.7) * 43758.5453; return x - Math.floor(x); }

  class JarvisCore {
    constructor(canvas) {
      this.cv = canvas;
      this.ctx = canvas.getContext('2d');
      this.profileName = 'neural';
      this.fpsCap = 60;
      this.quality = 'auto';
      this.sens = 1;
      this.auto = 1; // factor de calidad automática
      this.real = { state: 'idle', mic: 0, speak: 0, sub: '' };
      this.override = null;
      this.s = { mic: 0, speak: 0, morph: 0, err: 0, alert: 0, exec: 0, hueShift: 0, sat: 72, light: 62, spin: 0.1, glow: 0.55, listen: 0 };
      this.rot = { y: 0, x: 0.35 };
      this.fx = []; // ondas de choque, chispas
      this.waveHist = new Float32Array(120);
      this.micHist = new Float32Array(120);
      this.histI = 0;
      this.sprites = new Map();
      this.stats = { fps: 0, ms: 0, n: 0 };
      this._acc = { frames: 0, t0: 0, ms: 0 };
      this.running = false;
      this.last = 0;
      this.build();
      this.s.hueShift = this.P.hue;
      this._raf = (t) => this.frame(t);
      this.visible = true;
      document.addEventListener('visibilitychange', () => this.checkRun());
      if ('IntersectionObserver' in window) {
        new IntersectionObserver((es) => { this.visible = es[0].isIntersecting; this.checkRun(); }).observe(canvas);
      }
      if ('ResizeObserver' in window) new ResizeObserver(() => { this.resize(); this.build(); }).observe(canvas);
      this.resize();
    }
    get P() { return PROFILES[this.profileName] || PROFILES.neural; }
    setProfile(p) { if (PROFILES[p]) { this.profileName = p; this.build(); if (!this._started) this.s.hueShift = this.P.hue; } }
    setFps(f) { this.fpsCap = +f || 60; }
    setQuality(q) { this.quality = q; this.auto = 1; this.build(); }
    setSensitivity(v) { this.sens = +v || 1; }
    setReal(r) { Object.assign(this.real, r); }
    setOverride(st) { this.override = st || null; }
    // efectos ligados a eventos reales del Core
    pulse(kind) {
      if (kind === 'alert') this.fx.push({ k: 'shock', t: 0, life: 1.6 });
      else if (kind === 'tool') this.fx.push({ k: 'spark', t: 0, life: 1.2, a: Math.random() * TAU });
      else if (kind === 'heard') this.fx.push({ k: 'ripple', t: 0, life: 0.9 });
      else if (kind === 'error') this.fx.push({ k: 'glitch', t: 0, life: 0.8 });
      if (this.fx.length > 24) this.fx.shift();
    }
    count() {
      const area = (this.w * this.h) / (560 * 460);
      const q = this.quality === 'high' ? 1 : this.quality === 'medium' ? 0.65 : this.quality === 'low' ? 0.38 : this.auto;
      return Math.round(clamp(this.P.n * clamp(area, 0.35, 1.15) * q, 60, 1100));
    }
    build() {
      const n = this.count();
      this.n = n;
      this.sphere = fib(n);
      this.tor = torus(n);
      this.seed = Array.from({ length: n }, (_, i) => hash(i));
      // conexiones fijas entre vecinas (las partículas giran juntas: no hace falta recalcularlas)
      const links = [];
      const L = this.P.links > 0 ? 3 : 0;
      if (L) {
        const thr = 2.9 / Math.sqrt(n);
        for (let i = 0; i < n; i++) {
          let found = 0;
          const a = this.sphere[i];
          for (let j = i + 1; j < n && found < L; j++) {
            const b = this.sphere[j];
            const d = Math.hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
            if (d < thr) { links.push(i, j); found++; }
          }
        }
      }
      this.links = new Uint16Array(links);
      this.proj = new Float32Array(n * 4); // x, y, escala, profundidad
      this.orbits = [];
      for (let k = 0; k < this.P.orbits; k++) {
        this.orbits.push({ tiltX: 0.42 + k * 0.22, tiltZ: k * 1.15 + 0.45, rx: 1.4 + k * 0.16, ry: 0.62 + k * 0.06, speed: 0.55 + k * 0.23, phase: k * 2.1 });
      }
    }
    resize() {
      const dpr = Math.min(window.devicePixelRatio || 1, 2);
      const r = this.cv.getBoundingClientRect();
      this.w = Math.max(10, r.width);
      this.h = Math.max(10, r.height);
      this.cv.width = Math.round(this.w * dpr);
      this.cv.height = Math.round(this.h * dpr);
      this.ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
      this.sprites.clear();
    }
    sprite(h, s, l) {
      const key = ((h / 6) | 0) * 1000 + ((s / 10) | 0) * 10 + ((l / 10) | 0);
      let sp = this.sprites.get(key);
      if (sp) return sp;
      sp = document.createElement('canvas');
      sp.width = sp.height = 32;
      const g = sp.getContext('2d');
      const grd = g.createRadialGradient(16, 16, 0, 16, 16, 16);
      grd.addColorStop(0, `hsla(${h},${s}%,${Math.min(96, l + 28)}%,1)`);
      grd.addColorStop(0.25, `hsla(${h},${s}%,${l}%,0.85)`);
      grd.addColorStop(1, `hsla(${h},${s}%,${l}%,0)`);
      g.fillStyle = grd;
      g.fillRect(0, 0, 32, 32);
      this.sprites.set(key, sp);
      return sp;
    }
    checkRun() {
      const want = this.visible && !document.hidden && this.cv.offsetParent !== null;
      if (want && !this.running) { this.running = true; this.last = 0; requestAnimationFrame(this._raf); }
      else if (!want) this.running = false;
    }
    start() { this.checkRun(); }

    frame(t) {
      if (!this.running) return;
      this._started = true;
      requestAnimationFrame(this._raf);
      const minDt = 1000 / this.fpsCap - 1;
      if (this.last && t - this.last < minDt) return;
      const dt = this.last ? Math.min(0.1, (t - this.last) / 1000) : 1 / 60;
      this.last = t;
      const t0 = performance.now();
      this.update(dt, t / 1000);
      this.draw(t / 1000);
      // medición real y calidad automática
      const ms = performance.now() - t0;
      const a = this._acc;
      a.frames++; a.ms += ms;
      if (!a.t0) a.t0 = t;
      if (t - a.t0 >= 1000) {
        this.stats = { fps: Math.round((a.frames * 1000) / (t - a.t0)), ms: +(a.ms / a.frames).toFixed(2), n: this.n };
        if (this.quality === 'auto') {
          const budget = 1000 / this.fpsCap;
          const old = this.auto;
          if (this.stats.ms > budget * 0.45 && this.auto > 0.35) this.auto = Math.max(0.35, this.auto * 0.85);
          else if (this.stats.ms < budget * 0.15 && this.auto < 1) this.auto = Math.min(1, this.auto * 1.08);
          if (Math.abs(old - this.auto) > 0.05) this.build();
        }
        a.frames = 0; a.ms = 0; a.t0 = t;
        if (this.onStats) this.onStats(this.stats);
      }
    }

    update(dt, tt) {
      const st = this.override || this.real.state || 'idle';
      const S = STATES[st] || STATES.idle;
      const s = this.s;
      const demo = !!this.override;
      // en demostración se usan niveles sintéticos (se indica en la etiqueta); si no, los reales
      const mic = demo ? (st === 'listening' ? 0.45 + 0.4 * Math.abs(Math.sin(tt * 3.1) * Math.sin(tt * 1.3)) : 0) : this.real.mic;
      const spk = demo ? (st === 'speaking' ? 0.5 + 0.45 * Math.abs(Math.sin(tt * 7.3) * Math.sin(tt * 2.2)) : 0) : this.real.speak;
      s.mic = ease(s.mic, clamp(mic * this.sens, 0, 1.4), 14, dt);
      s.speak = ease(s.speak, clamp(spk * this.sens, 0, 1.4), 18, dt);
      s.morph = ease(s.morph, st === 'analyzing' ? 1 : 0, 2.6, dt);
      s.err = ease(s.err, st === 'error' ? 1 : 0, 2.2, dt);
      s.alert = ease(s.alert, st === 'alert' ? 1 : 0, 6, dt);
      s.exec = ease(s.exec, st === 'executing' ? 1 : 0, 5, dt);
      s.listen = ease(s.listen, st === 'listening' ? 1 : 0, 6, dt);
      const hue = S.fixedHue != null ? S.fixedHue : this.P.hue + S.hue;
      // tono por el camino corto
      let dh = ((hue - s.hueShift + 540) % 360) - 180;
      s.hueShift = (s.hueShift + dh * (1 - Math.exp(-4 * dt)) + 360) % 360;
      s.sat = ease(s.sat, S.sat, 4, dt);
      s.light = ease(s.light, S.light, 4, dt);
      s.spin = ease(s.spin, S.spin + s.speak * 0.15, 3, dt);
      s.glow = ease(s.glow, S.glow * this.P.glow, 4, dt);
      this.rot.y += s.spin * dt;
      this.rot.x = 0.35 + Math.sin(tt * 0.13) * 0.12;
      // historia de niveles (para las ondas sincronizadas con el audio real)
      this._h = (this._h || 0) + dt;
      if (this._h > 1 / 40) {
        this._h = 0;
        this.histI = (this.histI + 1) % this.waveHist.length;
        this.waveHist[this.histI] = s.speak;
        this.micHist[this.histI] = s.mic;
      }
      if (st === 'alert' && (!this._lastShock || tt - this._lastShock > 1.3)) { this._lastShock = tt; this.pulse('alert'); }
      if (st === 'executing' && (!this._lastSpark || tt - this._lastSpark > 0.35)) { this._lastSpark = tt; this.pulse('tool'); }
      for (const f of this.fx) f.t += dt;
      this.fx = this.fx.filter((f) => f.t < f.life);
      this.stateName = st;
      this.label = (S.label || st) + (demo ? ' · demostración' : '');
    }

    draw(tt) {
      const c = this.ctx, w = this.w, h = this.h, P = this.P, s = this.s;
      const cx = w / 2, cy = h * 0.47;
      const base = Math.min(w, h) * 0.27;
      const breathe = Math.sin(tt * 0.9) * 0.015; // deriva suave del reposo
      const R = base * (1 + breathe + s.mic * 0.22 + s.speak * 0.1 - s.err * 0.08);
      // fondo (rastro en los perfiles energéticos)
      c.globalCompositeOperation = 'source-over';
      if (P.trail) { c.fillStyle = `rgba(8,10,16,${1 - P.trail * 2.6})`; c.fillRect(0, 0, w, h); }
      else c.clearRect(0, 0, w, h);
      const H = s.hueShift, SAT = s.sat, LIG = s.light;
      c.globalCompositeOperation = 'lighter';

      // núcleo de energía
      const coreR = R * (0.55 + s.speak * 0.25 + s.exec * 0.08);
      let g = c.createRadialGradient(cx, cy, 0, cx, cy, coreR * 1.9);
      g.addColorStop(0, `hsla(${H + 20},${SAT}%,${Math.min(92, LIG + 25)}%,${0.55 * s.glow})`);
      g.addColorStop(0.35, `hsla(${H},${SAT}%,${LIG - 10}%,${0.22 * s.glow})`);
      g.addColorStop(1, `hsla(${H},${SAT}%,${LIG - 20}%,0)`);
      c.fillStyle = g;
      c.beginPath(); c.arc(cx, cy, coreR * 1.9, 0, TAU); c.fill();

      // rotación
      const cyR = Math.cos(this.rot.y), syR = Math.sin(this.rot.y), cxR = Math.cos(this.rot.x), sxR = Math.sin(this.rot.x);
      const persp = 2.6;
      const n = this.n, pr = this.proj, sp = this.sphere, to = this.tor, sd = this.seed;
      for (let i = 0; i < n; i++) {
        const a = sp[i], b = to[i], m = s.morph;
        let x = lerp(a[0], b[0], m), y = lerp(a[1], b[1], m), z = lerp(a[2], b[2], m);
        // escuchar: las partículas se separan con la voz entrante
        const jit = s.mic * 0.22 * (0.5 + sd[i]);
        // hablar: pulso radial que recorre la esfera con el audio real
        const wave = s.speak * 0.16 * Math.sin(tt * 9 + sd[i] * 12 + y * 3);
        let k = 1 + jit * Math.sin(tt * 6 + sd[i] * 40) + wave;
        // error: la estructura se fractura y cae
        if (s.err > 0.01) { k += s.err * (0.25 + sd[i] * 0.5); y -= s.err * 0.35 * sd[i]; }
        x *= k; y *= k; z *= k;
        // giro Y y X
        const x1 = x * cyR + z * syR, z1 = -x * syR + z * cyR;
        const y2 = y * cxR - z1 * sxR, z2 = y * sxR + z1 * cxR;
        const sc = persp / (persp - z2);
        pr[i * 4] = cx + x1 * R * sc;
        pr[i * 4 + 1] = cy + y2 * R * sc;
        pr[i * 4 + 2] = sc;
        pr[i * 4 + 3] = z2;
      }
      // conexiones neuronales
      const linkA = P.links * (0.35 + s.morph * 1.1 + s.exec * 0.6) * (1 - s.err * 0.85);
      if (linkA > 0.02 && this.links.length) {
        c.lineWidth = 0.6;
        c.strokeStyle = `hsla(${H + 10},${SAT}%,${LIG + 6}%,${clamp(linkA * 0.42, 0, 0.7)})`;
        c.beginPath();
        const L = this.links;
        for (let k = 0; k < L.length; k += 2) {
          const i = L[k] * 4, j = L[k + 1] * 4;
          if (pr[i + 3] < -0.35 && pr[j + 3] < -0.35) continue; // detrás: no se dibuja
          c.moveTo(pr[i], pr[i + 1]);
          c.lineTo(pr[j], pr[j + 1]);
        }
        c.stroke();
      }
      // partículas
      const flick = s.err > 0.3 ? 0.55 + 0.45 * Math.random() : 1;
      for (let i = 0; i < n; i++) {
        const sc = pr[i * 4 + 2], depth = pr[i * 4 + 3];
        const front = (depth + 1) / 2;
        const size = P.size * sc * (0.9 + front * 1.9) * (1 + s.speak * 0.5 * sd[i]) * (0.7 + sd[i] * 0.6);
        const alpha = clamp((0.18 + front * 0.82) * flick, 0.05, 1) * (P.vignette ? 0.7 + front * 0.3 : 1);
        const hh = H + (sd[i] - 0.5) * 30;
        c.globalAlpha = alpha;
        c.drawImage(this.sprite(hh, SAT, LIG), pr[i * 4] - size * 1.15, pr[i * 4 + 1] - size * 1.15, size * 2.3, size * 2.3);
      }
      c.globalAlpha = 1;

      // órbitas elípticas con electrones (átomo)
      for (const o of this.orbits) {
        const ct = Math.cos(o.tiltX), st_ = Math.sin(o.tiltX), cz = Math.cos(o.tiltZ + this.rot.y * 0.25), sz = Math.sin(o.tiltZ + this.rot.y * 0.25);
        const proj = (ang) => {
          let x = Math.cos(ang) * o.rx, y = Math.sin(ang) * o.ry, z = 0;
          const y1 = y * ct - z * st_, z1 = y * st_ + z * ct;
          const x2 = x * cz - y1 * sz, y2 = x * sz + y1 * cz;
          const sc = persp / (persp - z1 * 0.6);
          return [cx + x2 * R * sc, cy + y2 * R * sc, z1];
        };
        const orbA = (0.18 + s.exec * 0.35 + s.speak * 0.1) * (1 - s.err * 0.6);
        c.strokeStyle = `hsla(${H - 10},${SAT}%,${LIG}%,${orbA})`;
        c.lineWidth = 1;
        c.beginPath();
        if (s.err > 0.3) c.setLineDash([6, 9]);
        for (let k = 0; k <= 72; k++) { const p = proj((k / 72) * TAU); k ? c.lineTo(p[0], p[1]) : c.moveTo(p[0], p[1]); }
        c.stroke();
        c.setLineDash([]);
        const ne = P.electrons + Math.round(s.exec * 2);
        const sp_ = o.speed * (1 + s.exec * 2.4 + s.speak * 0.6) * (1 - s.err * 0.9);
        o.phase += sp_ * 0.016;
        for (let e = 0; e < ne; e++) {
          const ang = o.phase + (e / ne) * TAU;
          // estela
          for (let k = 6; k >= 0; k--) {
            const p = proj(ang - k * 0.05 * (1 + s.exec));
            const al = (1 - k / 7) * (0.9 - s.err * 0.6);
            c.globalAlpha = al;
            const sz2 = (k === 0 ? 7 : 4) * (p[2] > 0 ? 1.1 : 0.8);
            c.drawImage(this.sprite(H + 35, SAT, LIG + 8), p[0] - sz2, p[1] - sz2, sz2 * 2, sz2 * 2);
          }
        }
        c.globalAlpha = 1;
      }

      // ondas: voz de JARVIS (audio real) y voz entrante
      const ringR = R * 1.28;
      const drawRing = (hist, amp, hue, alpha, rr) => {
        const N = hist.length;
        c.beginPath();
        for (let k = 0; k <= N; k++) {
          const idx = (this.histI - (k % N) + N) % N;
          const v = hist[idx];
          const ang = (k / N) * TAU - Math.PI / 2;
          const r = rr + v * amp * (0.55 + 0.45 * Math.sin(k * 0.55 + tt * 3));
          const x = cx + Math.cos(ang) * r, y = cy + Math.sin(ang) * r;
          k ? c.lineTo(x, y) : c.moveTo(x, y);
        }
        c.strokeStyle = `hsla(${hue},${SAT}%,${Math.min(90, LIG + 12)}%,${alpha})`;
        c.lineWidth = 1.6;
        c.stroke();
      };
      if (s.speak > 0.02 || this.stateName === 'speaking') drawRing(this.waveHist, R * 0.26 * P.wave, H + 30, clamp(0.2 + s.speak * 0.7, 0, 0.75), ringR);
      if (s.listen > 0.05 || s.mic > 0.05) drawRing(this.micHist, R * 0.3 * P.wave, H - 20, clamp(0.15 + s.mic * 0.8, 0, 0.7) * Math.max(s.listen, 0.4), R * 1.12);

      // efectos de eventos
      for (const f of this.fx) {
        const p = f.t / f.life;
        if (f.k === 'shock') {
          c.strokeStyle = `hsla(32,95%,62%,${(1 - p) * 0.8})`;
          c.lineWidth = 3 * (1 - p) + 0.5;
          c.beginPath(); c.arc(cx, cy, R * (0.9 + p * 1.6), 0, TAU); c.stroke();
        } else if (f.k === 'ripple') {
          c.strokeStyle = `hsla(${H - 20},${SAT}%,${LIG + 10}%,${(1 - p) * 0.6})`;
          c.lineWidth = 1.5;
          c.beginPath(); c.arc(cx, cy, R * (1 + p * 0.7), 0, TAU); c.stroke();
        } else if (f.k === 'spark') {
          // trayectoria de una acción: del núcleo hacia fuera
          const r0 = R * 0.3, r1 = R * (0.3 + p * 1.5);
          const x0 = cx + Math.cos(f.a) * r0, y0 = cy + Math.sin(f.a) * r0, x1 = cx + Math.cos(f.a + p * 0.6) * r1, y1 = cy + Math.sin(f.a + p * 0.6) * r1;
          const gg = c.createLinearGradient(x0, y0, x1, y1);
          gg.addColorStop(0, `hsla(${H},${SAT}%,${LIG}%,0)`);
          gg.addColorStop(1, `hsla(${H + 40},${SAT}%,${LIG + 15}%,${1 - p})`);
          c.strokeStyle = gg;
          c.lineWidth = 2;
          c.beginPath(); c.moveTo(x0, y0); c.quadraticCurveTo(cx + Math.cos(f.a + 0.4) * r1 * 0.7, cy + Math.sin(f.a + 0.4) * r1 * 0.7, x1, y1); c.stroke();
          c.globalAlpha = 1 - p;
          c.drawImage(this.sprite(H + 40, SAT, LIG + 10), x1 - 6, y1 - 6, 12, 12);
          c.globalAlpha = 1;
        } else if (f.k === 'glitch') {
          c.fillStyle = `hsla(356,60%,55%,${(1 - p) * 0.25})`;
          for (let k = 0; k < 5; k++) c.fillRect(0, Math.random() * h, w, 2 + Math.random() * 6);
        }
      }
      // anillo roto del error
      if (s.err > 0.05) {
        c.strokeStyle = `hsla(356,70%,55%,${0.55 * s.err * (0.6 + 0.4 * Math.sin(tt * 7))})`;
        c.lineWidth = 2;
        for (let k = 0; k < 7; k++) {
          const a0 = (k / 7) * TAU + tt * 0.2, a1 = a0 + TAU / 7 * (0.35 + 0.3 * hash(k + Math.floor(tt * 2)));
          c.beginPath(); c.arc(cx, cy, R * 1.25, a0, a1); c.stroke();
        }
      }
      c.globalCompositeOperation = 'source-over';
      if (P.vignette) {
        const v = c.createRadialGradient(cx, cy, Math.min(w, h) * 0.25, cx, cy, Math.max(w, h) * 0.75);
        v.addColorStop(0, 'rgba(0,0,0,0)');
        v.addColorStop(1, 'rgba(0,0,0,0.65)');
        c.fillStyle = v;
        c.fillRect(0, 0, w, h);
      }
    }
  }
  window.JarvisCore = JarvisCore;
})();
