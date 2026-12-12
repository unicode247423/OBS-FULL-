/* SPDX-License-Identifier: LicenseRef-AIVC-NC-1.0 — Copyright (c) 2026 Nathanael Diaz — PRO para OBS Studio */
// PRO para OBS Studio — Panel del Creador
const $ = (s) => document.querySelector(s);
const $$ = (s) => [...document.querySelectorAll(s)];
let clips = [], status = {}, accounts = {}, storage = null, cur = null, curFmt = '9x16', fails = 0;
// abierto como panel acoplado de OBS (el cargador añade ?dock=1)
const DOCK = new URLSearchParams(location.search).has('dock');
document.body.classList.toggle('dock', DOCK);
// panel acoplado «Vertical 9:16» (como el de Aitum): solo el lienzo vertical, sin el menú lateral
const DOCKV = new URLSearchParams(location.search).get('dock') === 'vertical';
document.body.classList.toggle('dockv', DOCKV);
if (DOCKV && location.hash !== '#vertical') location.hash = '#vertical';

const api = async (path, opts = {}) => {
  const r = await fetch(path, { headers: { 'Content-Type': 'application/json' }, ...opts, body: opts.body ? JSON.stringify(opts.body) : undefined });
  const j = await r.json().catch(() => ({}));
  if (!r.ok) throw new Error(j.error || ('HTTP ' + r.status));
  return j;
};
const toast = (m, ms = 3600) => { const t = $('#toast'); t.textContent = m; t.classList.remove('hidden'); clearTimeout(toast._t); toast._t = setTimeout(() => t.classList.add('hidden'), ms); };
const esc = (s) => String(s ?? '').replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
const fmtDur = (s) => { s = Math.round(s || 0); return Math.floor(s / 60) + ':' + String(s % 60).padStart(2, '0'); };
const baseName = (p) => String(p || '').split(/[\\/]/).pop();
const dirName = (p) => { const s = String(p || ''); const i = Math.max(s.lastIndexOf('\\'), s.lastIndexOf('/')); return i > 0 ? s.slice(0, i) : s; };
const LAY = { circle: 'Cámara redonda', split: 'Cámara arriba', face: 'Rostro', blur: 'Difuso', center: 'Centro', wide: '16:9' };
const PLAT = {
  youtube: { n: 'YouTube Shorts', ic: '▶', c: '#ff0033', acc: 'youtube', max: 100 },
  tiktok: { n: 'TikTok', ic: '♪', c: '#111', acc: 'tiktok', max: 2200 },
  instagram: { n: 'Instagram Reels', ic: '◎', c: 'linear-gradient(45deg,#f58529,#dd2a7b,#8134af)', acc: 'meta', max: 2200 },
  facebook: { n: 'Facebook Reels', ic: 'f', c: '#1877f2', acc: 'meta', max: 2200 },
};
// mismo criterio que el motor para el nombre del archivo
const safeName = (t) => {
  let s = String(t || '').normalize('NFD').replace(/[̀-ͯ]/g, '').replace(/[^A-Za-z0-9-]+/g, '_').replace(/^_+|_+$/g, '');
  if (s.length > 80) { const c = s.lastIndexOf('_', 80); s = s.slice(0, c > 20 ? c : 80); }
  return s.replace(/[_.-]+$/, '');
};

// ---------- navegación ----------
function show(view) {
  if (!document.getElementById('v-' + view)) view = 'inicio';
  $$('.view').forEach((v) => v.classList.toggle('on', v.id === 'v-' + view));
  $$('nav a').forEach((a) => a.classList.toggle('on', a.dataset.view === view));
  if (view === 'cuentas') loadAccounts();
  if (view === 'ajustes') loadSettings();
  if (view === 'publicaciones') loadAutoPub();
}
function route() {
  const h = location.hash.slice(1);
  if (h.startsWith('clip=')) { show('clips'); const id = h.slice(5); const go = () => clips.length ? openEditor(id) : setTimeout(go, 300); go(); return; }
  if (!$('#editor').classList.contains('hidden')) { $('#editor').classList.add('hidden'); $('#edVideo').pause(); $('#srcVideo').pause(); cur = null; }
  show(h || 'inicio');
}
window.addEventListener('hashchange', route);

// ---------- datos ----------
async function refresh() {
  try { [clips, status] = await Promise.all([api('/api/clips'), api('/api/status')]); }
  catch (e) { $('#engineState').textContent = 'Sin conexión con el panel'; if (++fails >= 2) $('#offline').classList.remove('hidden'); return; }
  if (fails) { fails = 0; $('#offline').classList.add('hidden'); }
  $('#engineState').innerHTML = (status.engine_found ? '<span style="color:var(--ok)">●</span> Motor listo' : '<span style="color:var(--bad)">●</span> Motor no encontrado') + `<br><span class="small">v${esc(status.version)}</span>`;
  const active = (status.jobs || []).filter((j) => !['listo', 'publicado', 'error'].includes(j.status));
  $('#navJobs').textContent = active.length || '';
  applyMode(status.defaults?.work_mode || 'manual');
  renderJobs(active); renderGrid(); renderHome(); renderPubs();
  if (cur) { const n = clips.find((c) => c.id === cur.id); if (n) updateEditorLive(n); }
  if (location.hash === '#publicaciones') loadAutoPub();
}
async function refreshStorage() { try { storage = await api('/api/storage'); } catch (e) { } renderHome(); }

const jobIcon = (k) => (k === 'publish' ? '↗' : k === 'import' ? '⇩' : '✦');
function jobRow(j) {
  const col = j.status === 'error' ? 'var(--bad)' : (j.status === 'publicado' || j.status === 'listo') ? 'var(--ok)' : 'var(--warn)';
  return `<div class="job"><b>${jobIcon(j.kind)}</b><span>${esc(j.label)}</span><span style="color:${col}">${esc(j.status)}</span>
    ${['listo', 'publicado', 'error'].includes(j.status) ? `<span class="muted small">${esc(j.started.slice(11))} ${esc(j.detail || '')}</span>` : `<div class="bar"><i style="width:${Math.max(5, (j.progress || 0) * 100)}%"></i></div>`}</div>`;
}
function renderJobs(active) {
  $('#jobsBar').innerHTML = active.map(jobRow).join('');
  $('#activity').innerHTML = (status.jobs || []).map(jobRow).join('') || '<p class="muted">Sin actividad todavía. La captura continua revisa el directo cada 4,5 minutos.</p>';
}

function renderHome() {
  const today = new Date().toISOString().slice(0, 10);
  const nToday = clips.filter((c) => (c.created || '').startsWith(today)).length;
  const unpub = clips.filter((c) => c.status === 'listo' && !Object.values(c.publish || {}).some((x) => x.status === 'publicado')).length;
  const miss = clips.filter((c) => (c.missing || []).length).length;
  const ex = storage?.exports;
  const free = ex && ex.free_mb >= 0 ? (ex.free_mb / 1024).toFixed(1) + ' GB' : '—';
  const o = status.obs || {};
  const pill = $('#obsPill');
  if (!o.online) { pill.className = 'live off'; pill.textContent = '● OBS cerrado'; }
  else if (!o.ring_active) { pill.className = 'live warn'; pill.textContent = '● Búfer detenido'; }
  else { pill.className = 'live on'; pill.textContent = '● En línea'; }
  const buf = o.online && o.ring_active ? fmtDur(o.buffer_seconds).padStart(5, '0') : '—';
  $('#stats').innerHTML = `
    <div class="stat"><i class="ic">◷</i><b>${buf}</b><span>búfer de captura</span></div>
    <div class="stat"><i class="ic">▣</i><b>${clips.length}</b><span>clips generados</span></div>
    <div class="stat"><b>${nToday}</b><span>creados hoy</span></div>
    <div class="stat"><b>${unpub}</b><span>listos sin publicar</span></div>
    <div class="stat ${ex?.warning ? 'warn' : ''}"><b>${free}</b><span>libres para exportar</span></div>
    ${miss ? `<div class="stat warn"><b>${miss}</b><span>con el vídeo movido o borrado</span></div>` : ''}`;
  const warns = storage ? ['root', 'exports'].map((k) => storage[k]?.warning ? `${k === 'root' ? 'Carpeta principal' : 'Carpeta de exportados'}: ${storage[k].warning} (${storage[k].path})` : '').filter(Boolean) : [];
  $('#homeWarn').innerHTML = warns.map((w) => `<div class="alert">⚠ ${esc(w)} — <a href="#ajustes">Configuración</a></div>`).join('');
  $('#homeGrid').innerHTML = clips.slice(0, 6).map(card).join('') || '<p class="muted">Todavía no hay clips.</p>';
  renderReady(o);
  $('#homeJobs').innerHTML = (status.jobs || []).slice(0, 5).map(jobRow).join('') || '<p class="muted">Sin actividad todavía.</p>';
  bindCards('#homeGrid');
}

function renderReady(o) {
  let ic = 'off', t = 'OBS no está abierto', sub = 'Abre OBS con PRO para OBS Studio para capturar clips del directo.';
  if (o.online && o.detecting) { ic = ''; t = 'Momento detectado'; sub = 'Guardando el clip con unos segundos de reacción…'; }
  else if (o.online && o.ring_active) { ic = ''; t = 'Todo listo para crear clips';
    sub = o.continuous ? 'La IA está analizando tu transmisión de forma continua' : o.auto_detect ? 'Detección por audio activa' : 'Pulsa «Crear clip ahora» para guardar el momento'; }
  else if (o.online) { ic = 'warn'; t = 'El búfer de captura está detenido'; sub = 'Actívalo en Herramientas > PRO para OBS Studio.'; }
  const live = o.online && o.ring_active;
  const html = `<div class="rs"><span class="ok ${ic}">${ic === '' ? '✓' : '!'}</span><div><b>${esc(t)}</b><small>${esc(sub)}</small></div>
      <span class="eq ${live ? '' : 'idle'}">${'<i></i>'.repeat(12)}</span></div>
    <div class="acts"><button class="btn outline" id="btnCapture" ${live ? '' : 'disabled'} title="Guarda los últimos ${o.buffer_seconds || ''} s del búfer para que la IA produzca el clip">✂ Crear clip ahora</button>
      <button class="btn" onclick="importVideo()">＋ Importar vídeo</button></div>`;
  const r = $('#readyCard'); if (r._last !== html) { r.innerHTML = html; r._last = html; const b = $('#btnCapture'); if (b) b.onclick = captureNow; }
}
async function captureNow() {
  const b = $('#btnCapture'); if (b) b.disabled = true;
  try { await api('/api/capture/save', { method: 'POST' }); toast('Clip pedido a OBS: la IA lo producirá y aparecerá en Mis clips', 5000); }
  catch (e) { toast(e.message, 6000); }
  setTimeout(() => { if (b) b.disabled = false; }, 4000);
}

function pubDots(c) {
  const p = c.publish || {};
  return Object.keys(PLAT).map((k) => { const s = p[k]?.status; const cls = s === 'publicado' ? 'ok' : s === 'subiendo' ? 'up' : s === 'error' ? 'err' : '';
    return `<span class="dot ${cls}" title="${PLAT[k].n}: ${s || 'sin publicar'}">${PLAT[k].ic}</span>`; }).join('');
}
function card(c) {
  const fmt = c.main_fmt || '9x16', path = (c.paths || {})[fmt], miss = (c.missing || []).length > 0;
  const st = c.status === 'procesando' ? '<span class="badge b-state proc">Procesando</span>' : c.status === 'error' ? '<span class="badge b-state err">Error</span>' : miss ? '<span class="badge b-state err">Sin archivo</span>' : '';
  const lay = (c.layouts || {})['9x16'];
  const fi = (c.files_info || {})[fmt] || {};
  const res = fi.width ? `${fi.width}×${fi.height}${fi.fps ? ' · ' + Math.round(fi.fps) + ' fps' : ''}` : '';
  const role = c.event_role === 'duplicado' ? '<span class="badge b-ev dup" title="' + esc(c.event_reason || '') + '">Duplicado</span>' : c.event_role === 'version' || c.event_role === 'versión' ? '<span class="badge b-ev" title="' + esc(c.event_reason || '') + '">Versión</span>' : '';
  const canDrag = path && !miss && c.status === 'listo';
  return `<div class="clip" data-id="${esc(c.id)}" ${canDrag ? `draggable="true" data-fname="${esc(baseName(path))}" data-fmt="${fmt}"` : ''}>
    <div class="thumb"><img loading="lazy" src="/media/${encodeURIComponent(c.folder)}/thumb.jpg?v=${c.thumb_v}" onerror="this.style.display='none'">
      ${path && !miss ? `<video muted loop playsinline preload="none" data-src="/file/${encodeURIComponent(c.id)}/${fmt}?v=${encodeURIComponent(c.updated || '')}"></video>` : ''}
      <span class="badge b-score">★ ${Math.round(c.score || 0)}</span>${st}
      ${c.type_label ? `<span class="badge b-type">${esc(c.type_label)}</span>` : lay ? `<span class="badge b-type">${LAY[lay] || lay}</span>` : ''}
      <span class="badge b-dur">${fmtDur(c.duration_final)}</span>${role}</div>
    <div class="info"><div class="t">${esc(c.title || 'Clip')}</div>
      <div class="f ${miss ? 'miss' : ''}" title="${esc(path || '')}">${miss ? 'Vídeo no encontrado' : esc(baseName(path))}</div>
      <div class="m"><span>${esc((c.created || '').slice(5, 16))}${res ? ' · ' + res : ''}</span><span class="dots">${pubDots(c)}</span></div>
      ${canDrag ? `<div class="qa"><button data-a="play" title="Reproducir">▶</button><button data-a="folder" title="Abrir ubicación">📁</button><button data-a="copy" title="Copiar el vídeo (Ctrl+V para pegar)">⧉</button><button data-a="drag" title="Ventana para arrastrar">✥</button><button data-a="export" title="Re-exportar">⇪</button></div>` : ''}</div></div>`;
}
let trash = null, listView = false;
function renderGrid() {
  const q = $('#search').value.toLowerCase(), f = $('#filter').value;
  if (f === 'trash') return renderTrash(q);
  const list = clips.filter((c) => {
    const dup = c.event_role === 'duplicado';
    if (f === 'dup') { if (!c.event_role || c.event_role === 'principal') return false; }
    else if (dup) return false; // los duplicados se ocultan salvo en su filtro
    if (q && !((c.title || '') + ' ' + (c.transcript || '') + ' ' + (c.file_base || '')).toLowerCase().includes(q)) return false;
    const pub = Object.values(c.publish || {}).some((x) => x.status === 'publicado');
    if (f === 'listo' && c.status !== 'listo') return false;
    if (f === 'procesando' && c.status !== 'procesando') return false;
    if (f === 'pub' && !pub) return false;
    if (f === 'nopub' && pub) return false;
    if (f === 'missing' && !(c.missing || []).length) return false;
    if (f.startsWith('t:') && c.type !== f.slice(2)) return false;
    return true;
  });
  const hidden = clips.filter((c) => c.event_role === 'duplicado').length;
  const nv = clips.length - hidden; $('#clipCount').textContent = `${nv} ${nv === 1 ? 'vídeo' : 'vídeos'}${hidden ? ` · ${hidden} duplicados ocultos` : ''} · la puntuación es una estimación, no una promesa de visualizaciones`;
  $('#grid').classList.toggle('as-list', listView);
  $('#empty').classList.toggle('hidden', clips.length > 0);
  const html = list.map(card).join('');
  const g = $('#grid'); if (g._last !== html) { g.innerHTML = html; g._last = html; bindCards('#grid'); }
}
function bindCards(sel) {
  $$(sel + ' .clip').forEach((el) => {
    const v = el.querySelector('video');
    if (el.draggable) el.ondragstart = (e) => { // arrastre nativo desde el panel: el navegador entrega una copia del vídeo
      const url = `${location.origin}/file/${encodeURIComponent(el.dataset.id)}/${el.dataset.fmt}`;
      e.dataTransfer.effectAllowed = 'copy';
      e.dataTransfer.setData('DownloadURL', `video/mp4:${el.dataset.fname}:${url}`);
      if (v) v.pause();
    };
    el.querySelectorAll('.qa button').forEach((b) => (b.onclick = (e) => { e.stopPropagation(); quickAction(el.dataset.id, b.dataset.a); }));
    el.onmouseenter = () => { if (v) { if (!v.src) v.src = v.dataset.src; v.play().catch(() => {}); } };
    el.onmouseleave = () => { if (v) v.pause(); };
    el.onclick = () => openEditor(el.dataset.id);
  });
}
function renderPubs() {
  const rows = [];
  for (const c of clips) for (const [k, s] of Object.entries(c.publish || {})) rows.push({ c, k, s });
  rows.sort((a, b) => (b.s.at || '').localeCompare(a.s.at || ''));
  $('#pubList').innerHTML = rows.map(({ c, k, s }) => `<div class="pubrow"><span class="dot" style="background:${PLAT[k]?.c};color:#fff">${PLAT[k]?.ic || '?'}</span>
    <div><b>${esc(c.title)}</b><div class="muted small">${esc(PLAT[k]?.n || k)} · ${esc(s.at || '')}${s.note ? ' · ' + esc(s.note) : ''}${s.error ? ` · <span style="color:var(--bad)">${esc(s.error)}</span>` : ''}</div></div>
    <span>${s.status === 'publicado' && s.url ? `<a href="${esc(s.url)}" target="_blank">Ver</a>` : esc(s.status)}</span></div>`).join('')
    || '<p class="muted">Aún no has publicado nada. Abre un clip y ve a la pestaña Publicar.</p>';
}

async function importVideo() {
  toast('Elige el vídeo en la ventana que se abre…');
  try { const r = await api('/api/import', { method: 'POST', body: {} }); if (r.cancelled) return toast('Importación cancelada');
    toast(`Analizando ${r.file}: la IA buscará los mejores momentos`, 5000); refresh(); } catch (e) { toast('Error: ' + e.message); }
}
window.importVideo = importVideo;

// ---------- editor ----------
function setSeg(id, v) { $$(`#${id} button`).forEach((b) => b.classList.toggle('on', b.dataset.v === v)); }
function getSeg(id) { return $(`#${id} button.on`)?.dataset.v; }
$$('.seg').forEach((s) => s.addEventListener('click', (e) => { if (e.target.dataset.v) setSeg(s.id, e.target.dataset.v); }));
const fxMap = { fxVoice: 'voice_enhance', fxHD: 'enhance_video', fxIntro: 'intro_punch', fxZoom: 'zoom', fxShake: 'shake', fxTrans: 'transitions', fxSfx: 'sfx', fxHook: 'hook', fxCaps: 'captions', fxTrim: 'trim_silence', fxLoud: 'loudnorm' };

function openEditor(id) {
  const c = clips.find((x) => x.id === id); if (!c) return toast('Ese clip ya no está en la biblioteca');
  cur = c; curFmt = c.main_fmt || '9x16';
  const ed = c.edit || {};
  $('#editor').classList.remove('hidden');
  $('#edBig').classList.toggle('hidden', window.innerWidth >= 1000);
  $('#edTitle').textContent = c.title || 'Clip';
  $('#edSub').textContent = `${c.type_label || ''} ${c.created || ''} · ${c.trigger || ''}`;
  setSeg('layoutSeg', ed.layout || 'auto'); setSeg('capSeg', ({ amarillo: 'viral', verde: 'hormozi' })[ed.caption_style] || ed.caption_style || 'viral'); setSeg('trSeg', ed.transition_style || 'dinamico');
  for (const [el, k] of Object.entries(fxMap)) $('#' + el).checked = ed[k] !== false;
  $('#fxBar').checked = !!ed.progress_bar;
  $$('.fmtc').forEach((x) => (x.checked = (c.formats || ['9x16']).includes(x.value)));
  $('#faceInfo').textContent = c.face?.layout ? `IA: ${c.face.reason || ''} → ${LAY[c.face.layout] || c.face.layout}` : '';
  $('#txTitle').value = c.title || ''; $('#txHook').value = ed.hook_text || ''; $('#txDesc').value = c.description || '';
  $('#txTags').value = c.hashtags || ''; $('#txTranscript').textContent = c.transcript || '(sin voz transcrita)'; fileHint();
  const mo = c.moment || {}; $('#cutStart').value = (+mo.start || 0).toFixed(1); $('#cutEnd').value = (+mo.end || 0).toFixed(1);
  $('#srcVideo').src = '/source/' + encodeURIComponent(c.id); drawTimeline();
  $('#edScore').innerHTML = `<span class="sc">★ ${Math.round(c.score || 0)}/100</span> <span class="muted">${esc(c.score_note || '')}</span>
    <ul>${(c.reasons || []).map((r) => `<li>${esc(r.explicacion)} <span class="muted">(${esc(r.factor)} ${esc(r.valor)})</span></li>`).join('')}</ul>`;
  $('#cropX').value = ed.crop_x ?? 0.5; $('#cropY').value = ed.crop_y ?? 0.5; $('#cropZ').value = ed.crop_zoom ?? 1;
  $('#gainDb').value = ed.gain_db ?? 0; $('#gainTxt').textContent = ($('#gainDb').value > 0 ? '+' : '') + $('#gainDb').value + ' dB';
  $('#manualBox').classList.toggle('hidden', (ed.layout || 'auto') !== 'manual');
  $('#edPrev').classList.add('hidden'); prevAt = (c.preview || {}).at || '';
  loadSubs(c); expSig = JSON.stringify(c.exports || []); renderExport();
  renderFile(); renderFmtTabs(); loadVideo(); renderPublish(); loadAccounts(true);
  if (!location.hash.startsWith('#clip=')) history.replaceState(null, '', '#clip=' + id);
}
function renderFile() {
  const p = (cur.paths || {})[curFmt], miss = (cur.missing || []).includes(curFmt);
  const el = $('#edFile'); el.classList.toggle('miss', miss);
  el.innerHTML = p ? (miss ? `Vídeo no encontrado en <b>${esc(p)}</b> — fue movido o eliminado` : `Guardado en <span title="${esc(p)}">${esc(dirName(p))}\\</span><b>${esc(baseName(p))}</b>`) : 'Aún sin archivo';
  $('#edMissing').classList.toggle('hidden', !miss || cur.status === 'procesando');
  $('#edMissingTxt').textContent = miss ? 'Si lo moviste fuera de la carpeta de exportados, vuelve a producirlo o elimínalo de la biblioteca.' : '';
}
function fileHint() {
  const n = safeName($('#txTitle').value);
  $('#txFileHint').textContent = n ? `Se guarda como ${n}.mp4 (con su ficha .json y .txt)` : 'Sin título: se usará la fecha y el identificador del clip';
}
$('#txTitle').addEventListener('input', fileHint);
function renderFmtTabs() {
  const order = ['9x16', '1x1', '16x9'];
  const outs = Object.keys(cur.paths || {}).sort((a, b) => (a === cur.main_fmt ? -1 : b === cur.main_fmt ? 1 : order.indexOf(a) - order.indexOf(b)));
  $('#fmtTabs').innerHTML = outs.map((f) => `<button class="${f === curFmt ? 'on' : ''}" data-f="${f}">${f.replace('x', ':')}</button>`).join('');
  $$('#fmtTabs button').forEach((b) => (b.onclick = () => { curFmt = b.dataset.f; renderFmtTabs(); renderFile(); loadVideo(); }));
}
function loadVideo() {
  const v = $('#edVideo'), ph = $('.phone');
  ph.classList.toggle('sq', curFmt === '1x1'); ph.classList.toggle('wide', curFmt === '16x9');
  const url = `/file/${encodeURIComponent(cur.id)}/${curFmt}?v=${encodeURIComponent(cur.updated || cur.created || '')}`;
  if (v.dataset.url !== url) { v.src = url; v.dataset.url = url; }
  $('#edBusy').classList.toggle('hidden', cur.status !== 'procesando');
}
function updateEditorLive(n) {
  const was = cur.status; cur = n;
  const pv = n.preview || {};
  if (pv.at && pv.at !== prevAt) { prevAt = pv.at; $('#edPreview').disabled = false;
    if (pv.ok) { const v = $('#edVideo'); v.src = `/media/${encodeURIComponent(n.folder)}/${pv.file}?v=${encodeURIComponent(pv.at)}`; v.dataset.url = 'preview'; v.play().catch(() => {}); $('#edPrev').classList.remove('hidden'); toast(`Vista previa lista en ${Math.round(pv.seconds || 0)} s`); }
    else toast('La vista previa falló (ver preview.log)'); }
  const exSig = JSON.stringify(n.exports || []); if (exSig !== expSig) { expSig = exSig; renderExport(); }
  if (was === 'procesando' && n.status !== 'procesando') {
    $('#edVideo').dataset.url = ''; renderFmtTabs(); loadVideo(); drawTimeline();
    toast(n.status === 'listo' ? 'Clip producido de nuevo' : 'La producción falló (ver engine.log)');
  }
  $('#edTitle').textContent = n.title || 'Clip';
  renderFile(); $('#edBusy').classList.toggle('hidden', n.status !== 'procesando'); renderPublishStatus();
}
function drawTimeline() {
  const d = cur.source_duration || cur.moment?.end || 1, a = +$('#cutStart').value, b = +$('#cutEnd').value;
  $('#cutLen').value = fmtDur(b - a);
  const tl = $('#timeline'); tl.querySelectorAll('.tl-seg').forEach((x) => x.remove());
  $('#tlWin').style.left = (a / d * 100) + '%'; $('#tlWin').style.width = ((b - a) / d * 100) + '%';
  for (const s of (cur.segments || [])) { const el = document.createElement('div'); el.className = 'tl-seg'; el.style.left = (s[0] / d * 100) + '%'; el.style.width = ((s[1] - s[0]) / d * 100) + '%'; tl.appendChild(el); }
}
$('#srcVideo').addEventListener('timeupdate', () => { const d = cur?.source_duration || 1; $('#tlHead').style.left = ($('#srcVideo').currentTime / d * 100) + '%'; });
$('#timeline').addEventListener('click', (e) => { const r = e.currentTarget.getBoundingClientRect(); $('#srcVideo').currentTime = (e.clientX - r.left) / r.width * (cur.source_duration || 1); });
['cutStart', 'cutEnd'].forEach((id) => $('#' + id).addEventListener('input', drawTimeline));
$('#markIn').onclick = () => { $('#cutStart').value = $('#srcVideo').currentTime.toFixed(1); drawTimeline(); };
$('#markOut').onclick = () => { $('#cutEnd').value = $('#srcVideo').currentTime.toFixed(1); drawTimeline(); };
$('#cutReset').onclick = () => { const mo = cur.moment || {}; $('#cutStart').value = (+mo.start).toFixed(1); $('#cutEnd').value = (+mo.end).toFixed(1); drawTimeline(); };
$$('.tabs button').forEach((b) => (b.onclick = () => {
  $$('.tabs button').forEach((x) => x.classList.toggle('on', x === b));
  $$('.tab').forEach((t) => t.classList.toggle('on', t.id === 't-' + b.dataset.tab));
  $('.apply').classList.toggle('hidden', ['publish', 'text', 'export'].includes(b.dataset.tab));
}));
$('#edClose').onclick = () => { $('#editor').classList.add('hidden'); $('#edVideo').pause(); $('#srcVideo').pause(); cur = null; location.hash = '#clips'; };
async function openFile(play) {
  try { const r = await api(`/api/clips/${cur.id}/open?fmt=${curFmt}${play ? '&play=1' : ''}`, { method: 'POST' }); toast((play ? 'Abriendo ' : 'Carpeta abierta: ') + baseName(r.path)); }
  catch (e) { toast(e.message, 6000); refresh(); }
}
$('#edOpen').onclick = () => openFile(false);
$('#edPlay').onclick = () => openFile(true);
$('#edBig').onclick = () => api('/api/open-browser', { method: 'POST', body: { hash: 'clip=' + cur.id } }).then(() => toast('Editor abierto en una ventana grande'));
$('#edDelete').onclick = async () => {
  if (!confirm('¿Mover este clip y su vídeo a la papelera de PRO para OBS Studio?')) return;
  const r = await api(`/api/clips/${cur.id}/delete`, { method: 'POST' }); $('#edClose').onclick(); refresh(); toast('Movido a la papelera: ' + (r.trash || ''));
};
$('#edApply').onclick = async () => {
  const formats = $$('.fmtc').filter((x) => x.checked).map((x) => x.value);
  if (!formats.length) return toast('Elige al menos un formato');
  const a = +$('#cutStart').value, b = +$('#cutEnd').value;
  if (!(b - a >= 3)) return toast('El corte debe durar al menos 3 segundos');
  const edit = collectEdit(a, b);
  try { await api(`/api/clips/${cur.id}/edit`, { method: 'POST', body: { edit, formats } });
    cur.status = 'procesando'; $('#edBusy').classList.remove('hidden'); toast('Produciendo con tus ajustes…'); refresh(); } catch (e) { toast('Error: ' + e.message); }
};
$('#txSave').onclick = async () => {
  try {
    const r = await api(`/api/clips/${cur.id}/meta`, { method: 'POST', body: { title: $('#txTitle').value, description: $('#txDesc').value, hashtags: $('#txTags').value } });
    const ren = Object.values(r.renamed || {});
    toast(r.errors?.length ? r.errors.join(' · ') : ren.length ? 'Guardado. Archivo renombrado a ' + ren[0] : 'Texto guardado', 5000); refresh();
  } catch (e) { toast('Error: ' + e.message); }
};
$('#txCopy').onclick = () => { navigator.clipboard.writeText($('#txTitle').value + '\n\n' + $('#txDesc').value); toast('Copiado'); };

// ---------- publicar ----------
function adapt(k, title, desc, tags) { // propuesta por red; el usuario la puede editar
  const t = (title || '').trim(), d = (desc || '').trim();
  if (k === 'youtube') return { title: (t.includes('#Shorts') ? t : t + ' #Shorts').slice(0, 100), description: d };
  if (k === 'tiktok') return { title: t, description: (t + '\n\n' + d).slice(0, 2200) };
  return { title: t, description: (t + '\n\n' + d).slice(0, 2200) };
}
function renderPublish() {
  const pt = cur.platform_texts || {};
  $('#pubTargets').innerHTML = Object.entries(PLAT).map(([k, p]) => {
    const a = accounts[p.acc] || {}; const ok = a.connected && (k !== 'instagram' || (a.pages || []).some((x) => x.id === a.selected_page && x.ig));
    const sub = !a.connected ? 'No conectada' : (k === 'instagram' && !ok) ? 'Sin Instagram profesional vinculado' : a.account || '';
    const txt = pt[k] || adapt(k, cur.title, cur.description, cur.hashtags);
    return `<div class="pt ${ok ? '' : 'off'}"><label class="ph"><input type="checkbox" value="${k}" ${ok ? '' : 'disabled'}>
      <span class="dot" style="background:${p.c};color:#fff">${p.ic}</span><div><b>${p.n}</b><small>${esc(sub)}</small></div></label>
      <details><summary>Texto para ${p.n}</summary><label>Título<input data-pt="${k}" data-f="title" value="${esc(txt.title)}"></label>
      <label>Descripción<textarea data-pt="${k}" data-f="description" rows="3">${esc(txt.description)}</textarea></label></details></div>`;
  }).join('');
  renderPublishStatus();
}
function collectPlatformTexts() {
  const o = {}; $$('[data-pt]').forEach((el) => { (o[el.dataset.pt] ||= {})[el.dataset.f] = el.value; }); return o;
}
function renderPublishStatus() {
  if (!cur) return; const p = cur.publish || {};
  $('#pubStatus').innerHTML = Object.entries(p).map(([k, s]) => `<div class="ps"><b>${PLAT[k]?.n || k}</b> — ${esc(s.status)} ${s.status === 'subiendo' ? Math.round((s.progress || 0) * 100) + ' %' : ''}
    ${s.url ? `· <a href="${esc(s.url)}" target="_blank">abrir</a>` : ''} ${s.note ? `<div class="muted small">${esc(s.note)}</div>` : ''}${s.error ? `<div class="small" style="color:var(--bad)">${esc(s.error)}</div>` : ''}</div>`).join('');
}
$('#pubGo').onclick = async () => {
  const platforms = $$('#pubTargets input[type=checkbox]:checked').map((x) => x.value);
  if (!platforms.length) return toast('Marca al menos una red conectada (sección Cuentas)');
  try {
    await api(`/api/clips/${cur.id}/meta`, { method: 'POST', body: { platform_texts: collectPlatformTexts() } });
    let r = await api(`/api/clips/${cur.id}/publish`, { method: 'POST', body: { platforms, privacy: $('#pubPrivacy').value } });
    if (r.duplicates?.length) {
      const list = r.duplicates.map((d) => `• ${PLAT[d.platform]?.n || d.platform}: ${d.at}${d.url ? ' (' + d.url + ')' : ''}`).join('\n');
      if (confirm(`Este vídeo ya se publicó:\n${list}\n\n¿Publicarlo otra vez de todos modos?`)) {
        const again = await api(`/api/clips/${cur.id}/publish`, { method: 'POST', body: { platforms: r.duplicates.map((d) => d.platform), privacy: $('#pubPrivacy').value, force: true } });
        r = { started: [...r.started, ...again.started], errors: [...r.errors.filter((e) => !r.duplicates.some((d) => e.startsWith(d.platform + ':'))), ...again.errors] };
      } else r.errors = r.errors.filter((e) => !r.duplicates.some((d) => e.startsWith(d.platform + ':')));
    }
    toast(r.started.length ? 'Subiendo a ' + r.started.join(', ') : 'No se inició ninguna subida'); if (r.errors?.length) setTimeout(() => toast(r.errors.join(' · '), 6000), 1500); refresh();
  } catch (e) { toast('Error: ' + e.message); }
};

// ---------- cuentas ----------
async function loadAccounts(silent) {
  try { accounts = await api('/api/accounts'); } catch (e) { return; }
  if (cur) renderPublish(); if (silent) return;
  const cardA = (key, name, ic, color, extra = '') => {
    const a = accounts[key] || {};
    const st = a.connected ? `<span class="st ok">● Conectada${a.account ? ' como ' + esc(a.account) : ''}</span>` : a.configured ? '<span class="st muted">○ Sin conectar</span>' : '<span class="st" style="color:var(--warn)">Falta la app de desarrollador (Configuración)</span>';
    const btn = a.connected ? `<button class="btn" onclick="disconnect('${key}')">Desconectar</button>` : `<a class="btn primary" ${a.configured ? `href="/oauth/${key}/start" target="_blank"` : 'href="#ajustes"'}>Conectar</a>`;
    return `<div class="acc"><div class="h"><div class="ic" style="background:${color}">${ic}</div><div><b>${name}</b><br>${st}</div></div>${extra}${btn}</div>`;
  };
  const m = accounts.meta || {};
  const pages = (m.pages || []).length ? `<label>Página de Facebook (y su Instagram)<select onchange="selPage(this.value)">${m.pages.map((p) => `<option value="${esc(p.id)}" ${p.id === m.selected_page ? 'selected' : ''}>${esc(p.name)}${p.ig ? ' · IG @' + esc(p.ig) : ''}</option>`).join('')}</select></label>` : '';
  $('#accounts').innerHTML = cardA('youtube', 'YouTube Shorts', '▶', '#ff0033', '<p class="muted small">Vertical, hasta 3 min.</p>') + cardA('tiktok', 'TikTok', '♪', '#111', '<p class="muted small">API oficial de publicación.</p>') + cardA('meta', 'Facebook + Instagram', 'f', 'linear-gradient(45deg,#1877f2,#dd2a7b)', '<p class="muted small">Reels en tu página y en tu Instagram profesional.</p>' + pages);
}
window.disconnect = async (k) => { await api(`/api/accounts/${k}/disconnect`, { method: 'POST' }); loadAccounts(); };
window.selPage = async (id) => { await api('/api/accounts/meta/page', { method: 'POST', body: { page: id } }); loadAccounts(); };

// ---------- configuración ----------
function storeRow(label, s, key, note) {
  const ok = s && s.exists && s.writable && !s.warning;
  return `<div class="store"><b>${label}</b><span class="p">${esc(s?.path || '')}</span>
    ${key ? `<button class="btn" onclick="pickStorage('${key}')">Cambiar…</button>` : '<span></span>'}
    <span class="w">${s?.warning ? '⚠ ' + esc(s.warning) : `<span class="okk">✓ Disponible · ${s && s.free_mb >= 0 ? (s.free_mb / 1024).toFixed(1) + ' GB libres' : ''}</span>`}${note ? ` <span class="muted">· ${esc(note)}</span>` : ''}</span></div>`;
}
async function loadSettings() {
  await refreshStorage();
  const s = storage || {};
  $('#storage').innerHTML = storeRow('Carpeta principal', s.root, 'root', s.root_pending ? `Cambiará a ${s.root_pending} al reiniciar OBS` : 'Búfer y proyectos') +
    storeRow('Vídeos exportados', s.exports, 'exports', 'Vídeos con el título de la IA') +
    storeRow('Másteres', s.masters, 'masters', s.masters?.exists ? 'Copia de alta calidad de cada clip' : 'Se crea con el primer clip') +
    storeRow('Originales (búfer)', s.raw, null, 'Dentro de la carpeta principal') + storeRow('Proyectos', s.projects, null, 'Miniaturas, subtítulos y registros');
  const st = await api('/api/settings'), a = st.app || {};
  $('#defCat').value = st.defaults?.category || 'gaming'; $('#defLang').value = st.defaults?.lang || 'auto'; $('#defFmt').value = st.defaults?.formats || '9x16';
  $('#ytId').value = a.youtube?.client_id || ''; $('#ytSecret').value = a.youtube?.client_secret || '';
  $('#ttKey').value = a.tiktok?.client_key || ''; $('#ttSecret').value = a.tiktok?.client_secret || '';
  $('#fbId').value = a.meta?.app_id || ''; $('#fbSecret').value = a.meta?.app_secret || ''; $('#fbVer').value = a.meta?.graph_version || '';
  const acc = await api('/api/accounts');
  $('#ytRedir').textContent = 'URI de redirección: ' + acc.youtube.redirect; $('#ttRedir').textContent = 'URI de redirección (Desktop): ' + acc.tiktok.redirect; $('#fbRedir').textContent = 'URI de redirección OAuth: ' + acc.meta.redirect;
  $('#keepMasters').checked = s.keep_masters !== false;
  setSeg('modeSeg', st.defaults?.work_mode || 'manual'); modeHint(); loadUsage(); loadProfiles();
  $('#info').textContent = `Panel ${status.version}\nMotor: ${status.engine}\nApps incluidas en el producto: ${st.builtin_apps ? 'sí' : 'no'}`;
}
window.pickStorage = async (key) => {
  toast('Elige la carpeta en la ventana que se abre…');
  const r = await api('/api/storage/pick', { method: 'POST' }); if (!r.path) return toast('Sin cambios');
  try { await api('/api/storage', { method: 'POST', body: { [key]: r.path } }); toast(key === 'root' ? 'Carpeta principal guardada: se usará al reiniciar OBS' : 'Los próximos vídeos se guardarán en ' + r.path, 6000); loadSettings(); }
  catch (e) { toast('No se pudo usar esa carpeta: ' + e.message, 7000); }
};
$('#saveDefaults').onclick = async () => { await api('/api/settings', { method: 'POST', body: { defaults: { category: $('#defCat').value, lang: $('#defLang').value, formats: $('#defFmt').value } } }); toast('Guardado'); };
$('#saveApps').onclick = async () => {
  await api('/api/settings', { method: 'POST', body: { app: { youtube: { client_id: $('#ytId').value.trim(), client_secret: $('#ytSecret').value.trim() }, tiktok: { client_key: $('#ttKey').value.trim(), client_secret: $('#ttSecret').value.trim() }, meta: { app_id: $('#fbId').value.trim(), app_secret: $('#fbSecret').value.trim(), graph_version: $('#fbVer').value.trim() } } } });
  toast('Credenciales guardadas en este equipo');
};
$('#btnExports').onclick = async () => { await refreshStorage(); if (storage?.exports?.path) api('/api/open-library', { method: 'POST' }); };

// ---------- inicio ----------
$('#search').oninput = renderGrid; $('#filter').onchange = renderGrid;
route(); refresh(); refreshStorage(); setInterval(refresh, 3000); setInterval(refreshStorage, 30000);


// ---------- v0.4: arrastrar, copiar, biblioteca, edición, exportación, espacio y publicación automática ----------
let prevAt = '', expSig = '', subs = [], profiles = [];
const GB = (b) => (b / 1073741824).toFixed(b > 1073741824 * 10 ? 0 : 1) + ' GB';
const MB = (b) => b >= 1073741824 ? GB(b) : Math.round(b / 1048576) + ' MB';

async function quickAction(id, a) {
  const c = clips.find((x) => x.id === id); if (!c) return;
  const fmt = c.main_fmt || '9x16';
  try {
    if (a === 'play' || a === 'folder') { const r = await api(`/api/clips/${id}/open?fmt=${fmt}${a === 'play' ? '&play=1' : ''}`, { method: 'POST' }); toast((a === 'play' ? 'Abriendo ' : 'Carpeta abierta: ') + baseName(r.path)); }
    else if (a === 'copy') { const r = await api(`/api/clips/${id}/copy?fmt=${fmt}`, { method: 'POST' }); toast('Vídeo copiado: pégalo con Ctrl+V en una carpeta, el escritorio o la web (' + baseName(r.path) + ')', 5000); }
    else if (a === 'drag') { await api(`/api/clips/${id}/dragtile?fmt=${fmt}`, { method: 'POST' }); toast('Arrastra el vídeo desde la ventanita que acaba de abrirse', 5000); }
    else if (a === 'export') { openEditor(id); $('[data-tab=export]').click(); }
  } catch (e) { toast(e.message, 6000); refresh(); }
}
$('#edCopy').onclick = () => quickAction(cur.id, 'copy');
$('#edDrag').onclick = () => quickAction(cur.id, 'drag');
$('#btnView').onclick = () => { listView = !listView; $('#btnView').textContent = listView ? '☰' : '▦'; $('#grid')._last = ''; renderGrid(); };
$('#filter').addEventListener('change', () => { trash = null; $('#grid')._last = ''; renderGrid(); });

async function renderTrash(q) {
  if (!trash) { trash = []; try { trash = await api('/api/trash'); } catch (e) { } }
  const list = trash.filter((c) => !q || (c.title || '').toLowerCase().includes(q));
  $('#clipCount').textContent = `${trash.length} en la papelera · los vídeos se conservan hasta que los restaures o los borres tú desde la carpeta`;
  $('#empty').classList.add('hidden');
  const html = list.map((c) => `<div class="clip trashed"><div class="thumb"><img loading="lazy" src="/trash-media/${encodeURIComponent(c.folder)}/thumb.jpg" onerror="this.style.display='none'">
    <span class="badge b-score">★ ${Math.round(c.score || 0)}</span><span class="badge b-dur">${fmtDur(c.duration_final)}</span></div>
    <div class="info"><div class="t">${esc(c.title || 'Clip')}</div><div class="m"><span>${esc((c.created || '').slice(5, 16))}</span></div>
    <div class="qa"><button data-f="${esc(c.folder)}" class="restore">↺ Restaurar</button></div></div></div>`).join('') || '<p class="muted">La papelera está vacía.</p>';
  const g = $('#grid'); g.innerHTML = html; g._last = '';
  $$('#grid .restore').forEach((b) => (b.onclick = async () => {
    try { const r = await api(`/api/trash/${encodeURIComponent(b.dataset.f)}/restore`, { method: 'POST' }); toast(r.ok ? 'Clip restaurado' : r.errors.join(' · ')); trash = null; await refresh(); renderGrid(); }
    catch (e) { toast(e.message, 6000); }
  }));
}

// edición: encuadre manual, volumen, subtítulos
$('#layoutSeg').addEventListener('click', () => $('#manualBox').classList.toggle('hidden', getSeg('layoutSeg') !== 'manual'));
$('#gainDb').oninput = () => ($('#gainTxt').textContent = ($('#gainDb').value > 0 ? '+' : '') + $('#gainDb').value + ' dB');
function collectEdit(a, b) {
  const edit = { layout: getSeg('layoutSeg'), caption_style: getSeg('capSeg'), transition_style: getSeg('trSeg'), progress_bar: $('#fxBar').checked, start: a, end: b, hook_text: $('#txHook').value.trim(),
    crop_x: +$('#cropX').value, crop_y: +$('#cropY').value, crop_zoom: +$('#cropZ').value, gain_db: +$('#gainDb').value };
  for (const [el, k] of Object.entries(fxMap)) edit[k] = $('#' + el).checked;
  const lines = collectSubs(); edit.caption_lines = lines.edited ? lines.lines : [];
  return edit;
}
async function loadSubs(c) {
  subs = []; $('#subsList').innerHTML = '<p class="muted">Cargando…</p>';
  const saved = (c.edit || {}).caption_lines || [];
  if (saved.length) { subs = saved.map((x) => ({ ...x, orig: null })); return drawSubs(true); }
  let words = [];
  try { const r = await fetch(`/media/${encodeURIComponent(c.folder)}/words.json`); if (r.ok) words = await r.json(); } catch (e) { }
  if (!Array.isArray(words)) words = words.words || [];
  const a = +(c.moment || {}).start || 0, b = +(c.moment || {}).end || 1e9;
  let line = null;
  for (const w of words) {
    const ws = +(w.start ?? w.s ?? 0), we = +(w.end ?? w.e ?? ws), t = String(w.text ?? w.w ?? w.word ?? '').trim();
    if (!t || we < a || ws > b) continue;
    if (!line || line.n >= 5 || ws - line.end > 0.7) { line = { start: ws, end: we, text: t, n: 1 }; subs.push(line); }
    else { line.end = we; line.text += ' ' + t; line.n++; }
  }
  subs.forEach((x) => (x.orig = x.text)); drawSubs(false);
}
function drawSubs(edited) {
  $('#subsList').innerHTML = subs.length ? subs.map((x, i) => `<div class="sub"><span class="muted small">${x.start.toFixed(1)}–${x.end.toFixed(1)} s</span><input data-i="${i}" value="${esc(x.text)}"></div>`).join('')
    : '<p class="muted">Este clip no tiene voz transcrita, así que no hay subtítulos que editar.</p>';
  $('#subsList').dataset.edited = edited ? '1' : '';
  $$('#subsList input').forEach((el) => (el.oninput = () => { subs[+el.dataset.i].text = el.value; $('#subsList').dataset.edited = '1'; }));
}
function collectSubs() {
  const edited = $('#subsList').dataset.edited === '1' && subs.some((x) => x.orig === null || x.text !== x.orig);
  return { edited, lines: subs.map((x) => ({ start: +x.start.toFixed(2), end: +x.end.toFixed(2), text: x.text.trim() })).filter((x) => x.text) };
}
$('#subsReset').onclick = async () => { if (!cur) return; cur.edit = { ...(cur.edit || {}), caption_lines: [] }; await loadSubs(cur); toast('Se usará la transcripción automática'); };

$('#edPreview').onclick = async () => {
  const a = +$('#cutStart').value, b = +$('#cutEnd').value;
  if (!(b - a >= 3)) return toast('El corte debe durar al menos 3 segundos');
  try { await api(`/api/clips/${cur.id}/preview`, { method: 'POST', body: { edit: collectEdit(a, b) } }); $('#edPreview').disabled = true; toast('Generando la vista previa rápida…', 5000);
    setTimeout(() => ($('#edPreview').disabled = false), 90000); } catch (e) { toast(e.message, 6000); }
};
$('#prevBack').onclick = () => { $('#edVideo').dataset.url = ''; $('#edPrev').classList.add('hidden'); loadVideo(); };

// exportación por perfil
async function loadProfilesData() { try { profiles = (await api('/api/profiles')).profiles; } catch (e) { } return profiles; }
async function renderExport() {
  if (!cur) return; if (!profiles.length) await loadProfilesData();
  const dur = cur.duration_final || cur.duration || 0;
  $('#expProfiles').innerHTML = profiles.map((p) => {
    const over = p.max_seconds && dur > p.max_seconds;
    return `<div class="xp"><div><b>${esc(p.name)}</b><small class="muted">${p.width}×${p.height} · ${p.fps} fps · ${p.video_kbps ? p.video_kbps / 1000 + ' Mbps' : 'calidad ' + (p.quality || 20)}${p.folder ? ' · ' + esc(p.folder) : ''}</small>
      ${over ? `<small style="color:var(--warn)">Dura ${Math.round(dur)} s; ${esc(p.name)} admite hasta ${p.max_seconds} s</small>` : ''}</div><button class="btn" data-p="${esc(p.id)}">Exportar</button></div>`;
  }).join('');
  $$('#expProfiles button').forEach((b) => (b.onclick = async () => {
    try { const r = await api(`/api/clips/${cur.id}/export`, { method: 'POST', body: { profile: b.dataset.p, format: curFmt } }); toast('Exportando…' + (r.warnings?.length ? ' ' + r.warnings.join(' ') : ''), 5000); refresh(); }
    catch (e) { toast(e.message, 6000); }
  }));
  const ex = cur.exports || [];
  $('#expList').innerHTML = ex.map((e) => `<div class="xp"><div><b>${esc(e.profile_name || e.profile)}</b>${e.stale ? ' <span class="pill warn">anterior a la última edición</span>' : ''}
      <small class="muted">${esc(baseName(e.path))} · ${e.width}×${e.height} · ${Math.round(e.fps || 0)} fps · ${MB(e.bytes || 0)} · ${esc(e.at || '')}</small></div>
      <span class="xa"><button class="btn ghost" data-a="play" data-p="${esc(e.profile)}" title="Reproducir">▶</button><button class="btn ghost" data-a="folder" data-p="${esc(e.profile)}" title="Abrir ubicación">📁</button>
      <button class="btn ghost" data-a="copy" data-p="${esc(e.profile)}" title="Copiar">⧉</button><button class="btn ghost" data-a="drag" data-p="${esc(e.profile)}" title="Arrastrar">✥</button></span></div>`).join('')
    || '<p class="muted small">Todavía no hay exportaciones con perfil. El vídeo principal ya está guardado con el perfil Original.</p>';
  $$('#expList button').forEach((b) => (b.onclick = async () => {
    try { await api(`/api/clips/${cur.id}/export-open`, { method: 'POST', body: { profile: b.dataset.p, action: b.dataset.a } });
      toast(b.dataset.a === 'copy' ? 'Vídeo copiado: pégalo con Ctrl+V' : b.dataset.a === 'drag' ? 'Arrastra el vídeo desde la ventanita' : 'Abierto'); } catch (e) { toast(e.message, 6000); }
  }));
}

// modo de trabajo
const MODE_HINT = { auto: 'La IA crea los clips y, si activas la publicación automática, los pone en cola para tus redes (con límites y sin duplicados).',
  manual: 'La IA crea los clips; tú decides qué publicar y cuándo.', export: 'Solo se crean y exportan vídeos. Se ocultan las opciones de publicación.' };
function modeHint() { $('#modeHint').textContent = MODE_HINT[getSeg('modeSeg')] || ''; }
function applyMode(m) {
  document.body.classList.toggle('mode-export', m === 'export');
  document.body.classList.toggle('mode-auto', m === 'auto');
}
$('#modeSeg').addEventListener('click', async () => { modeHint(); const m = getSeg('modeSeg'); applyMode(m);
  try { await api('/api/settings', { method: 'POST', body: { defaults: { work_mode: m } } }); toast('Modo guardado'); } catch (e) { toast(e.message); } });

// espacio y másteres
async function loadUsage() {
  let u; try { u = await api('/api/storage/usage'); } catch (e) { return; }
  const row = (n, x, note) => `<div class="u"><b>${n}</b><span>${MB(x.unique_bytes)}${x.bytes !== x.unique_bytes ? ` <small class="muted">(${MB(x.bytes - x.unique_bytes)} compartidos con el máster)</small>` : ''}</span><small class="muted">${x.files} archivos${note ? ' · ' + note : ''}</small></div>`;
  $('#usage').innerHTML = row('Másteres', u.masters, '') + row('Vídeos exportados', u.exports, '') + row('Grabaciones del búfer', u.raw, 'se conservan siempre') +
    row('Proyectos', u.projects, 'miniaturas, subtítulos, registros') + row('Papelera', u.trash, '') + (u.raw_trash.files ? row('Grabaciones apartadas', u.raw_trash, 'raw\\_papelera') : '') +
    `<div class="u tot"><b>Total</b><span>${MB(u.total_bytes)}</span><small class="muted">${u.exports.free_mb >= 0 ? (u.exports.free_mb / 1024).toFixed(1) + ' GB libres en el disco de exportación' : ''}</small></div>`;
}
$('#keepMasters').onchange = async () => { try { await api('/api/storage', { method: 'POST', body: { keep_masters: $('#keepMasters').checked } }); toast($('#keepMasters').checked ? 'Se guardará un máster de cada clip' : 'Los próximos clips no guardarán máster'); } catch (e) { toast(e.message); } };
$('#mastersDry').onclick = async () => {
  const days = prompt('Calcular la limpieza de másteres de clips con más de cuántos días (0 = todos):', '30'); if (days === null) return;
  const body = { mode: +days > 0 ? 'older' : 'all', days: +days, dry_run: true };
  const r = await api('/api/masters/clean', { method: 'POST', body });
  const n = r.masters.length;
  $('#cleanOut').innerHTML = `<div class="alert">${n} másteres · se liberarían <b>${MB(r.freed_bytes)}</b>${r.shared_bytes ? ` · ${MB(r.shared_bytes)} son el mismo archivo que el vídeo exportado y no liberan espacio` : ''}${r.skipped.length ? ` · ${r.skipped.length} se conservan porque son la única copia` : ''}
    ${n ? `<br><button class="btn danger" id="mastersGo">Eliminar estos ${n} másteres</button>` : ''}</div>`;
  const g = $('#mastersGo'); if (g) g.onclick = async () => {
    if (!confirm(`¿Eliminar ${n} másteres? Los vídeos exportados no se tocan, pero ya no podrás re-exportar esos clips con la calidad del máster.`)) return;
    const d = await api('/api/masters/clean', { method: 'POST', body: { ...body, dry_run: false } }); toast(`Másteres eliminados: ${d.masters.length} · liberado ${MB(d.freed_bytes)}`, 6000); $('#cleanOut').innerHTML = ''; loadUsage();
  };
};
$('#rawReport').onclick = async () => {
  const r = await api('/api/storage/raw');
  const unused = r.files.filter((f) => !f.clips.length && !f.in_use);
  $('#cleanOut').innerHTML = `<div class="alert">${r.files.length} grabaciones en el búfer · ${unused.length} sin ningún clip (${MB(r.unused_bytes)}).<br><span class="small">${esc(r.note)}</span>
    <div class="rawl">${r.files.map((f) => `<label><input type="checkbox" value="${esc(f.name)}" ${f.clips.length || f.in_use ? 'disabled' : ''}> ${esc(f.name)} · ${MB(f.bytes)} · ${f.clips.length ? f.clips.length + ' clips la usan' : f.in_use ? 'grabándose' : 'sin clips'}</label>`).join('')}</div>
    ${unused.length ? '<button class="btn" id="rawMove">Mover las marcadas a la papelera de grabaciones</button>' : ''}</div>`;
  const m = $('#rawMove'); if (m) m.onclick = async () => {
    const names = $$('.rawl input:checked').map((x) => x.value); if (!names.length) return toast('Marca alguna grabación');
    if (!confirm(`Mover ${names.length} grabaciones a raw\\_papelera? No se borran: puedes devolverlas.`)) return;
    const d = await api('/api/storage/raw/trash', { method: 'POST', body: { names } }); toast(`Movidas: ${d.moved.length}${d.errors.length ? ' · ' + d.errors.join(' · ') : ''}`, 6000); $('#cleanOut').innerHTML = ''; loadUsage();
  };
};

// perfiles
async function loadProfiles() { await loadProfilesData(); renderProfiles(); }
function renderProfiles() {
  $('#profiles').innerHTML = profiles.map((p, i) => `<div class="prof" data-i="${i}"><input data-k="name" value="${esc(p.name)}" title="Nombre">
    <input data-k="width" type="number" value="${p.width}" title="Ancho"><input data-k="height" type="number" value="${p.height}" title="Alto">
    <input data-k="fps" type="number" value="${p.fps}" title="Fotogramas por segundo"><input data-k="video_kbps" type="number" value="${p.video_kbps || 0}" title="Kbps de vídeo (0 = calidad constante)">
    <input data-k="audio_kbps" type="number" value="${p.audio_kbps || 192}" title="Kbps de audio"><input data-k="folder" value="${esc(p.folder || '')}" placeholder="Carpeta (vacío = exportados)" title="Carpeta de este perfil">
    <button class="btn ghost" data-del="${i}" title="Quitar">✕</button></div>`).join('') + '<p class="hint">Nombre · ancho × alto · fps · kbps de vídeo (0 = calidad constante) · kbps de audio · carpeta</p>';
  $$('#profiles [data-del]').forEach((b) => (b.onclick = () => { readProfiles(); profiles.splice(+b.dataset.del, 1); renderProfiles(); }));
}
function readProfiles() {
  $$('#profiles .prof').forEach((row) => { const p = profiles[+row.dataset.i]; if (!p) return;
    row.querySelectorAll('input').forEach((el) => { p[el.dataset.k] = el.type === 'number' ? +el.value : el.value; }); });
}
$('#profAdd').onclick = () => { readProfiles(); profiles.push({ id: 'perfil-' + Date.now().toString(36), name: 'Nuevo perfil', width: 1080, height: 1920, fps: 30, video_kbps: 8000, audio_kbps: 192, folder: '' }); renderProfiles(); };
$('#profSave').onclick = async () => { try { readProfiles(); const r = await api('/api/profiles', { method: 'POST', body: { profiles } }); profiles = r.profiles; renderProfiles(); toast('Perfiles guardados'); } catch (e) { toast(e.message, 6000); } };
$('#profReset').onclick = async () => { if (!confirm('¿Restaurar los perfiles de fábrica? Se pierden los cambios.')) return; const r = await api('/api/profiles', { method: 'POST', body: { reset: true } }); profiles = r.profiles; renderProfiles(); toast('Perfiles de fábrica restaurados'); };

// cola de publicación desde el editor
$('#pubQueue').onclick = async () => {
  const platforms = $$('#pubTargets input[type=checkbox]:checked').map((x) => x.value);
  if (!platforms.length) return toast('Marca al menos una red');
  try { await api(`/api/clips/${cur.id}/meta`, { method: 'POST', body: { platform_texts: collectPlatformTexts() } });
    const r = await api('/api/autopublish/queue', { method: 'POST', body: { clip_id: cur.id, platforms, confirmed: true } });
    toast(`En la cola: ${r.added.map((x) => PLAT[x.platform]?.n).join(', ') || 'nada'}${r.errors.length ? ' · ' + r.errors.join(' · ') : ''}`, 6000); } catch (e) { toast(e.message, 6000); }
};

// publicación automática
const QST = { pendiente: 'En espera', simulado: 'Simulado', enviado: 'Enviado', bloqueado: 'Bloqueado' };
async function loadAutoPub() {
  let d; try { d = await api('/api/autopublish'); } catch (e) { return; }
  const s = d.settings, el = $('#autoPub');
  const plat = Object.entries(d.policies).map(([k, pol]) => { const pc = s.platforms[k] || {}, u = d.usage[k] || {};
    return `<div class="ap"><label class="tg"><input type="checkbox" data-ap="${k}" data-f="enabled" ${pc.enabled ? 'checked' : ''}><span></span><div><b>${esc(pol.name)}</b><small>${esc(pol.note)}</small></div></label>
      <div class="row"><label>Máx. en 24 h<input type="number" min="0" max="${pol.cap_24h}" data-ap="${k}" data-f="daily_limit" value="${pc.daily_limit}"></label>
      <label>Espera mínima (min)<input type="number" min="${pol.min_gap_min}" data-ap="${k}" data-f="min_gap_min" value="${pc.min_gap_min}"></label>
      <span class="muted small">Tope oficial ${pol.cap_24h}/24 h · hoy: ${u.published_24h} publicadas${u.simulated_24h ? `, ${u.simulated_24h} simuladas` : ''}</span></div></div>`; }).join('');
  const q = d.queue.slice().reverse().map((it) => `<div class="qrow"><span class="dot" style="background:${PLAT[it.platform]?.c};color:#fff">${PLAT[it.platform]?.ic}</span>
    <div><b>${esc(it.title)}</b><div class="muted small">${esc(PLAT[it.platform]?.n)} · ${esc(it.origin === 'auto' ? 'automático' : 'desde el panel')} · ${esc(it.added)}${it.reason ? ' · ' + esc(it.reason) : ''}${it.dup_url ? ` · <a href="${esc(it.dup_url)}" target="_blank">ver publicación</a>` : ''}</div></div>
    <span class="qs ${esc(it.status)}">${esc(QST[it.status] || it.status)}</span>
    <span>${it.status === 'pendiente' && !it.confirmed && !d.policies[it.platform]?.auto_allowed ? `<button class="btn ghost" data-q="${esc(it.id)}" data-a="confirm">Confirmar</button>` : ''}
    ${it.status === 'bloqueado' || it.status === 'simulado' ? `<button class="btn ghost" data-q="${esc(it.id)}" data-a="retry">Reintentar</button>` : ''}<button class="btn ghost" data-q="${esc(it.id)}" data-a="remove">✕</button></span></div>`).join('');
  const html = `<h3>Publicación automática <span class="pill">${s.enabled ? (s.dry_run ? 'simulación' : 'activa') : 'apagada'}</span></h3>
    <p class="muted">Solo usa las APIs oficiales de cada red. Respeta sus límites, deja una espera entre publicaciones y nunca publica dos veces el mismo vídeo en la misma red. Los clips que ya existían no se publican solos: solo los nuevos.</p>
    <div class="toggles two"><label class="tg"><input type="checkbox" id="apOn" ${s.enabled ? 'checked' : ''}><span></span><div><b>Activar</b><small>Pone en cola los clips nuevos que superen la puntuación</small></div></label>
      <label class="tg"><input type="checkbox" id="apSim" ${s.dry_run ? 'checked' : ''}><span></span><div><b>Modo simulación</b><small>Comprueba límites y duplicados sin subir nada</small></div></label></div>
    <label>Puntuación mínima <input type="number" id="apMin" min="0" max="100" value="${s.min_score}"></label>
    ${plat}<button class="btn primary" id="apSave">Guardar</button>
    <h4>Cola</h4>${q || '<p class="muted small">La cola está vacía.</p>'}`;
  if (el._last === html) return; el._last = html; el.innerHTML = html;
  $('#apSave').onclick = async () => {
    const platforms = {}; $$('[data-ap]').forEach((x) => { (platforms[x.dataset.ap] ||= {})[x.dataset.f] = x.type === 'checkbox' ? x.checked : +x.value; });
    if ($('#apOn').checked && !$('#apSim').checked && !confirm('La publicación automática subirá vídeos a tus redes sin preguntarte cada vez (salvo TikTok, que siempre pide confirmación). ¿Activarla?')) return;
    try { await api('/api/autopublish', { method: 'POST', body: { enabled: $('#apOn').checked, dry_run: $('#apSim').checked, min_score: +$('#apMin').value, platforms } }); toast('Publicación automática guardada'); el._last = ''; loadAutoPub(); } catch (e) { toast(e.message); }
  };
  $$('#autoPub [data-q]').forEach((b) => (b.onclick = async () => { await api(`/api/autopublish/queue/${b.dataset.q}/${b.dataset.a}`, { method: 'POST' }); el._last = ''; loadAutoPub(); }));
}

// ---------- v0.5: AI Reaction Studio ----------
const RS = { cfg: null, live: null, since: 0, timer: null, sources: [], dwell: null, events: [] };
const G_LABEL = { open_palm: 'Mano abierta', fist: 'Puño cerrado', thumbs_up: 'Pulgar arriba', thumbs_down: 'Pulgar abajo', point: 'Señalar', two: 'Dos dedos',
  three: 'Tres dedos', four: 'Cuatro dedos', pinch: 'Pellizcar (agarrar)', spread: 'Separar los dedos', squeeze: 'Juntar los dedos', swipe_left: 'Mano a la izquierda',
  swipe_right: 'Mano a la derecha', swipe_up: 'Mano arriba', swipe_down: 'Mano abajo', two_hands: 'Acercar / alejar las manos', none: '—' };
const A_LABEL = { none: 'Nada', activate: 'Activar el control', cancel: 'Cancelar / soltar', confirm: 'Confirmar', move_cam: 'Agarrar y mover la cámara',
  bigger: 'Agrandar la cámara', smaller: 'Reducir la cámara', resize_two_hands: 'Cambiar el tamaño con dos manos', cam_left: 'Cámara a la izquierda', cam_right: 'Cámara a la derecha',
  cam_up: 'Cámara arriba', cam_down: 'Cámara abajo', next_layout: 'Siguiente diseño', prev_layout: 'Diseño anterior', save_clip: 'Guardar clip', toggle_director: 'Activar / pausar el director',
  toggle_cam: 'Mostrar / ocultar la cámara', next_scene: 'Siguiente escena', prev_scene: 'Escena anterior', toggle_recording: 'Iniciar / detener la grabación' };
const GESTURE_KEYS = ['open_palm', 'fist', 'thumbs_up', 'thumbs_down', 'point', 'two', 'three', 'four', 'pinch', 'spread', 'squeeze', 'swipe_left', 'swipe_right', 'swipe_up', 'swipe_down', 'two_hands'];
const STATIC_G = ['open_palm', 'fist', 'thumbs_up', 'thumbs_down', 'point', 'two', 'three', 'four'];
const rsCmd = (body) => api('/api/studio/cmd', { method: 'POST', body }).catch((e) => toast(e.message, 5000));

$$('#rsTabs button').forEach((b) => (b.onclick = () => {
  $$('#rsTabs button').forEach((x) => x.classList.toggle('on', x === b));
  $$('#v-studio .rt').forEach((t) => t.classList.toggle('on', t.id === 'rt-' + b.dataset.rt));
  if (b.dataset.rt === 'src') rsSources();
}));

async function rsLoad() {
  try { RS.cfg = await api('/api/studio/config'); } catch (e) { return; }
  const c = RS.cfg;
  $('#rsGestOn').checked = !!c.gestures_enabled; $('#rsNeedArm').checked = c.require_activation !== false; $('#rsInvert').checked = c.invert_x !== false;
  $('#rsGain').value = c.gain || 1.8; $('#rsGainTxt').textContent = (+$('#rsGain').value).toFixed(1) + '×';
  $('#rsDirOn').checked = !!c.director_enabled; $('#rsSmall').value = c.director?.small ?? 0.22; $('#rsLarge').value = c.director?.large ?? 0.34; rsDirTxt();
  $('#rsGpu').value = c.gpu || 'cpu';
  const opts = (sel) => Object.entries(A_LABEL).map(([k, v]) => `<option value="${k}" ${k === sel ? 'selected' : ''}>${esc(v)}</option>`).join('');
  const confirmSet = new Set((c.confirm || []).map((x) => x.action));
  $('#rsMap').innerHTML = GESTURE_KEYS.map((g) => `<div class="mrow"><span>${esc(G_LABEL[g])}</span><select data-g="${g}">${opts(c.actions?.[g] || 'none')}</select></div>`).join('') +
    `<p class="hint">Piden confirmación (pulgar arriba): ${['toggle_cam', 'toggle_recording', 'next_scene', 'prev_scene', 'save_clip', 'next_layout'].map((a) =>
      `<label class="chk"><input type="checkbox" data-conf="${a}" ${confirmSet.has(a) || a === 'toggle_recording' ? 'checked' : ''} ${a === 'toggle_recording' ? 'disabled' : ''}> ${esc(A_LABEL[a])}</label>`).join(' ')}</p>`;
  rsSeqRender();
  rsLayoutsRender();
}
function rsSeqRender() {
  const seqs = RS.cfg.sequences || [];
  const gsel = (v) => STATIC_G.map((g) => `<option value="${g}" ${g === v ? 'selected' : ''}>${esc(G_LABEL[g])}</option>`).join('');
  const asel = (v) => Object.entries(A_LABEL).map(([k, l]) => `<option value="${k}" ${k === v ? 'selected' : ''}>${esc(l)}</option>`).join('');
  $('#rsSeq').innerHTML = seqs.map((s, i) => `<div class="mrow seq" data-i="${i}"><select data-s="0">${gsel(s.steps?.[0])}</select><span>→</span><select data-s="1">${gsel(s.steps?.[1])}</select>
    <span>=</span><select data-sa>${asel(s.action)}</select><button class="btn ghost" data-sdel="${i}">✕</button></div>`).join('') || '<p class="muted small">Sin secuencias.</p>';
  $$('#rsSeq [data-sdel]').forEach((b) => (b.onclick = () => { rsReadSeq(); RS.cfg.sequences.splice(+b.dataset.sdel, 1); rsSeqRender(); }));
}
function rsReadSeq() {
  RS.cfg.sequences = $$('#rsSeq .seq').map((r) => ({ steps: [r.querySelector('[data-s="0"]').value, r.querySelector('[data-s="1"]').value], action: r.querySelector('[data-sa]').value }));
}
$('#rsSeqAdd').onclick = () => { rsReadSeq(); (RS.cfg.sequences ||= []).push({ steps: ['fist', 'open_palm'], action: 'toggle_cam' }); rsSeqRender(); };
$('#rsGain').oninput = () => ($('#rsGainTxt').textContent = (+$('#rsGain').value).toFixed(1) + '×');
async function rsSaveCfg(part, msg) {
  try { const r = await api('/api/studio/config', { method: 'POST', body: part }); RS.cfg = r.config; toast(msg || 'Guardado'); } catch (e) { toast(e.message, 5000); }
}
$('#rsSave').onclick = () => {
  const actions = {}; $$('#rsMap [data-g]').forEach((s) => (actions[s.dataset.g] = s.value));
  const confirm = $$('#rsMap [data-conf]').filter((c) => c.checked).map((c) => ({ action: c.dataset.conf }));
  rsReadSeq();
  rsSaveCfg({ actions, confirm, sequences: RS.cfg.sequences, require_activation: $('#rsNeedArm').checked, invert_x: $('#rsInvert').checked, gain: +$('#rsGain').value }, 'Gestos guardados');
};
$('#rsGestOn').onchange = () => { rsCmd({ type: 'gestures', a: $('#rsGestOn').checked ? 1 : 0 }); };
$('#rsPractice').onchange = () => rsCmd({ type: 'calibration', a: $('#rsPractice').checked ? 1 : 0 });
$('#rsNeedArm').onchange = $('#rsInvert').onchange = () => rsSaveCfg({ require_activation: $('#rsNeedArm').checked, invert_x: $('#rsInvert').checked }, 'Guardado');
$('#rsRecal').onclick = () => { rsCmd({ type: 'recalibrate' }); toast('Recalibrando: deja las manos quietas un momento'); };
$('#rsConfirm').onclick = () => rsCmd({ type: 'confirm', a: 1 });
$('#rsCancel').onclick = () => rsCmd({ type: 'confirm', a: 0 });
$('#rsDirOn').onchange = () => rsCmd({ type: 'director', a: $('#rsDirOn').checked ? 1 : 0 });
function rsDirTxt() { $('#rsSmallTxt').textContent = Math.round($('#rsSmall').value * 100) + ' %'; $('#rsLargeTxt').textContent = Math.round($('#rsLarge').value * 100) + ' %'; }
$('#rsSmall').oninput = $('#rsLarge').oninput = rsDirTxt;
$('#rsDirSave').onclick = () => rsSaveCfg({ director: { small: +$('#rsSmall').value, large: +$('#rsLarge').value } }, 'Director guardado');
$$('.rs-nudge [data-n]').forEach((b) => (b.onclick = () => { const [x, y, k] = b.dataset.n.split(',').map(Number); rsCmd({ type: 'nudge', x, y, dx: k }); }));
$('#rsVis').onclick = () => rsCmd({ type: 'cam_visible', a: 2 });

function rsLayoutsRender() {
  const ls = RS.cfg?.layouts || [];
  $('#rsLayouts').innerHTML = ls.map((l, i) => `<div class="lrow"><button class="btn gx" data-l="${esc(l.name)}">${esc(l.name)}</button>
    <small class="muted">${esc({ rounded: 'redondeada', circle: 'circular', square: 'rectangular', none: 'sin forma' }[l.shape] || l.shape)}${l.split ? ' · pantalla dividida' : ''} · ${Math.round((l.w || 0) * 100)} %</small>
    <button class="btn ghost" data-ldel="${i}" title="Borrar">✕</button></div>`).join('');
  $$('#rsLayouts [data-l]').forEach((b) => (b.onclick = () => rsCmd({ type: 'layout', text: b.dataset.l })));
  $$('#rsLayouts [data-ldel]').forEach((b) => (b.onclick = () => { const ls2 = [...RS.cfg.layouts]; ls2.splice(+b.dataset.ldel, 1); rsSaveCfg({ layouts: ls2 }, 'Diseño borrado').then(rsLayoutsRender); }));
}
$('#rsLSave').onclick = async () => {
  const p = RS.live?.plugin; if (!p) return toast('OBS no está conectado');
  const name = $('#rsLName').value.trim() || 'Mi diseño ' + ((RS.cfg.layouts || []).length + 1);
  const ls = (RS.cfg.layouts || []).filter((l) => l.name !== name);
  ls.push({ name, x: +p.cam[0].toFixed(3), y: +p.cam[1].toFixed(3), w: +p.cam[2].toFixed(3), shape: $('#rsLShape').value, opacity: +$('#rsLOpacity').value, border: $('#rsLShape').value === 'none' ? 0 : 6 });
  await rsSaveCfg({ layouts: ls }, 'Diseño guardado: ' + name); rsLayoutsRender();
};

async function rsSources() {
  try { RS.sources = await api('/api/studio/sources'); } catch (e) { RS.sources = []; }
  const p = RS.live?.plugin || {};
  const opt = (sel) => '<option value="">(elige una fuente)</option>' + RS.sources.map((s) => `<option value="${esc(s.name)}" ${s.name === sel ? 'selected' : ''}>${esc(s.name)}${s.feed ? ' · ' + (s.feed === 'camera' ? 'cámara ✓' : 'contenido ✓') : ''}</option>`).join('');
  $('#rsCamSel').innerHTML = opt(RS.cfg?.camera_source || p.cam_source);
  $('#rsContSel').innerHTML = opt(RS.cfg?.content_source || p.content_source);
}
$('#rsCamSetup').onclick = async () => { const n = $('#rsCamSel').value; if (!n) return toast('Elige tu cámara');
  await rsCmd({ type: 'setup_feed', text: n, a: 0 }); await rsSaveCfg({ camera_source: n }, 'Cámara preparada: ' + n); setTimeout(rsSources, 3500); };
$('#rsContSetup').onclick = async () => { const n = $('#rsContSel').value; if (!n) return toast('Elige la fuente del contenido');
  await rsCmd({ type: 'setup_feed', text: n, a: 1 }); await rsSaveCfg({ content_source: n }, 'Contenido preparado: ' + n); setTimeout(rsSources, 3500); };
$('#rsSrcSave').onclick = () => rsSaveCfg({ gpu: $('#rsGpu').value }, 'Guardado: se usará al reiniciar el motor de visión');

// --- vista en vivo ---
const HAND_EDGES = [[0, 1], [1, 2], [2, 3], [3, 4], [0, 5], [5, 6], [6, 7], [7, 8], [5, 9], [9, 10], [10, 11], [11, 12], [9, 13], [13, 14], [14, 15], [15, 16], [13, 17], [0, 17], [17, 18], [18, 19], [19, 20]];
function rsDraw(d) {
  const cv = $('#rsCanvas'), g = cv.getContext('2d'), W = cv.width, H = cv.height;
  g.fillStyle = '#0b0d11'; g.fillRect(0, 0, W, H);
  g.strokeStyle = 'rgba(255,255,255,.06)'; for (let i = 1; i < 4; i++) { g.beginPath(); g.moveTo(W * i / 4, 0); g.lineTo(W * i / 4, H); g.stroke(); }
  const mir = RS.cfg?.invert_x !== false; // dibujar como un espejo: como te ves
  const X = (x) => (mir ? 1 - x : x) * W, Y = (y) => y * H;
  if (d.face?.present) { const b = d.face.box; g.strokeStyle = 'rgba(61,220,151,.6)'; g.lineWidth = 2; g.strokeRect(Math.min(X(b[0]), X(b[2])), Y(b[1]), Math.abs(X(b[2]) - X(b[0])), Y(b[3]) - Y(b[1])); }
  for (const h of d.hands || []) {
    const act = h.gesture === 'pinch' ? '#3ddc97' : '#ff7a1a';
    g.strokeStyle = act; g.lineWidth = 3; g.lineCap = 'round';
    for (const [a, b] of HAND_EDGES) { g.beginPath(); g.moveTo(X(h.lm[a][0]), Y(h.lm[a][1])); g.lineTo(X(h.lm[b][0]), Y(h.lm[b][1])); g.stroke(); }
    g.fillStyle = '#fff'; for (const p of h.lm) { g.beginPath(); g.arc(X(p[0]), Y(p[1]), 3, 0, 7); g.fill(); }
    g.fillStyle = act; g.font = '600 15px Segoe UI, sans-serif'; g.fillText(G_LABEL[h.gesture] || h.gesture, X(h.lm[0][0]) - 30, Y(h.lm[0][1]) + 24);
  }
  if (!d.hands?.length) { g.fillStyle = 'rgba(255,255,255,.35)'; g.font = '15px Segoe UI, sans-serif'; g.fillText(d.engine?.status === 'listo' ? 'Muestra la mano a la cámara' : 'Motor de visión: ' + (d.engine?.status || 'detenido'), 20, H - 20); }
}
function rsUpdate(d) {
  RS.live = d;
  const p = d.plugin || {}, e = d.engine || {};
  const pill = $('#rsPill');
  if (!d.online) { pill.className = 'live off'; pill.textContent = '● OBS sin PRO para OBS Studio 0.5'; }
  else if (e.status === 'listo') { pill.className = 'live on'; pill.textContent = `● ${e.provider} · ${Math.round(e.fps)} fps · ${Math.round(e.ms_hands)} ms`; }
  else { pill.className = 'live warn'; pill.textContent = '● Visión: ' + (e.status || (p.gestures || p.director ? 'arrancando' : 'en reposo')); }
  if (document.activeElement !== $('#rsGestOn')) $('#rsGestOn').checked = !!p.gestures;
  if (document.activeElement !== $('#rsDirOn')) $('#rsDirOn').checked = !!p.director;
  $('#rsPractice').checked = !!p.calibration;
  const h0 = (d.hands || [])[0];
  $('#rsGesture').textContent = h0 ? (G_LABEL[h0.gesture] || '…') + (p.calibration && RS.cfg ? ' → ' + (A_LABEL[RS.cfg.actions?.[h0.gesture]] || 'nada') : '') : '—';
  $('#rsArmed').classList.toggle('hidden', !p.armed);
  $('#rsArmed').textContent = p.dragging ? 'Moviendo la cámara' : 'Control activo';
  $('#rsPending').classList.toggle('hidden', !p.pending);
  $('#rsPendingTxt').textContent = p.pending ? '¿' + (A_LABEL[p.pending] || p.pending) + '?' : '';
  $('#rsLast').textContent = p.last_action || 'Haz un gesto delante de la cámara';
  for (const ev of d.events || []) { RS.events.unshift((ev.type === 'gesture' ? G_LABEL[ev.gesture] : ({ pinch_start: 'Agarrar', pinch_end: 'Soltar', swipe_left: 'Deslizar ←', swipe_right: 'Deslizar →', swipe_up: 'Deslizar ↑', swipe_down: 'Deslizar ↓', spread: 'Separar dedos', squeeze: 'Juntar dedos', hands_apart: 'Separar manos', hands_closer: 'Acercar manos', sequence: 'Secuencia', hands_lost: 'Manos fuera' }[ev.type] || ev.type))); }
  RS.events = RS.events.filter((x) => x !== 'pinch_move').slice(0, 8);
  RS.since = d.event_head || RS.since;
  $('#rsEvents').innerHTML = RS.events.map((x) => `<span>${esc(x)}</span>`).join('');
  rsDraw(d);
  // composición
  if (p.cam) { const b = $('#rsCamBox'); b.style.left = p.cam[0] * 100 + '%'; b.style.top = p.cam[1] * 100 + '%'; b.style.width = p.cam[2] * 100 + '%'; b.style.height = p.cam[3] * 100 + '%'; b.classList.toggle('off', !p.cam_visible); }
  $('#rsCompInfo').textContent = p.cam_source ? `Cámara: ${p.cam_source}${p.layout ? ' · diseño ' + p.layout : ''}${p.content_source ? ' · contenido: ' + p.content_source : ''}` : 'Prepara tu cámara en «Cámara y fuentes».';
  // director
  $('#rsReason').textContent = p.director ? (p.director_reason || 'Observando…') : 'Director apagado';
  const s = d.signals || {}, ex = d.expr || {};
  $('#rsMeters').innerHTML = [['Alegría', s.smile], ['Sorpresa', s.surprise], ['Intensidad', s.intensity], ['Movimiento', s.motion]].map(([n, v]) =>
    `<div class="meter"><span>${n}</span><div class="bar"><i style="width:${Math.round((v || 0) * 100)}%"></i></div></div>`).join('') + (d.face?.present ? '' : '<p class="muted small">No se ve tu rostro.</p>');
  const cb = d.content?.busy || [0, 0, 0, 0];
  $$('#rsCorners i').forEach((el, i) => { el.style.opacity = d.content?.valid ? 0.15 + cb[i] * 0.85 : 0.1; el.textContent = d.content?.valid ? Math.round(cb[i] * 100) : ''; });
  $('#rsEngine').textContent = `Motor de visión: ${e.status || 'detenido'}${e.message ? ' · ' + e.message : ''}${e.fps ? ` · ${Math.round(e.fps)} fps · manos ${(+e.ms_hands).toFixed(1)} ms · rostro ${(+e.ms_face).toFixed(1)} ms` : ''}`;
  rsPointer(d);
}
async function rsTick() {
  if (location.hash !== '#studio') { RS.timer = null; $('#gxCursor').classList.add('hidden'); return; }
  try { rsUpdate(await api('/api/studio/live?since=' + RS.since)); } catch (e) { }
  RS.timer = setTimeout(rsTick, 120);
}
// señalar con el índice = cursor; mantenerlo 1,2 s sobre un botón lo pulsa
function rsPointer(d) {
  if ((RS.cfg?.vmd?.mode || 'momentos') !== 'control') { $('#gxCursor').classList.add('hidden'); RS.dwell = null; return; } // dirigir el vídeo, no la interfaz
  const cur = $('#gxCursor'), h = (d.hands || []).find((x) => x.gesture === 'point');
  if (!h || !d.plugin?.gestures) { cur.classList.add('hidden'); RS.dwell = null; return; }
  const mir = RS.cfg?.invert_x !== false;
  const tip = h.lm[8], x = ((mir ? 1 - tip[0] : tip[0]) - 0.15) / 0.7 * innerWidth, y = (tip[1] - 0.12) / 0.6 * innerHeight;
  const cx = Math.max(0, Math.min(innerWidth - 1, x)), cy = Math.max(0, Math.min(innerHeight - 1, y));
  cur.classList.remove('hidden'); cur.style.left = cx + 'px'; cur.style.top = cy + 'px';
  const el = document.elementFromPoint(cx, cy)?.closest('.gx');
  if (!el) { RS.dwell = null; cur.style.setProperty('--p', 0); return; }
  if (!RS.dwell || RS.dwell.el !== el) RS.dwell = { el, t0: performance.now() };
  const p = Math.min(1, (performance.now() - RS.dwell.t0) / 1200);
  cur.style.setProperty('--p', p);
  if (p >= 1) { el.click(); el.classList.add('gx-hit'); setTimeout(() => el.classList.remove('gx-hit'), 400); RS.dwell = { el, t0: performance.now() + 1500 }; }
}
window.addEventListener('hashchange', () => { if (location.hash === '#studio') { rsLoad(); if (!RS.timer) rsTick(); } });
if (location.hash === '#studio') { rsLoad(); rsTick(); }

// --- edición posterior (reacciones a partir de grabaciones) ---
async function rpPick(id) {
  toast('Elige el archivo en la ventana que se abre…');
  try { const r = await api('/api/pick-video', { method: 'POST' }); if (r.path) $(id).value = r.path; } catch (e) { toast(e.message); }
}
$('#rpPickContent').onclick = () => rpPick('#rpContent');
$('#rpPickCamera').onclick = () => rpPick('#rpCamera');
$('#rpGo').onclick = async () => {
  const body = { content: $('#rpContent').value, camera: $('#rpCamera').value, format: $('#rpFormat').value, layout: $('#rpLayout').value, subs: $('#rpSubs').checked };
  if ($('#rpOffset').value !== '') body.offset = +$('#rpOffset').value;
  try { await api('/api/react', { method: 'POST', body }); $('#rpStatus').textContent = 'Creando la reacción: sincronizar, analizar tu cámara y componer puede tardar unos minutos. Aparecerá en Vídeos terminados.'; toast('Creando la reacción…', 5000); }
  catch (e) { toast(e.message, 6000); }
};
function rpRender() {
  const list = clips.filter((c) => c.type === 'reaccion');
  $('#rpList').innerHTML = list.map((c) => { const r = c.react || {};
    return `<div class="rp" data-id="${esc(c.id)}"><img src="/media/${encodeURIComponent(c.folder)}/thumb.jpg?v=${c.thumb_v}" onerror="this.style.visibility='hidden'">
      <div><b>${esc(c.title)}</b><small class="muted">${esc(c.status)} · ${fmtDur(c.duration_final)} · desfase ${(+r.offset || 0).toFixed(2)} s${r.offset_manual ? ' (manual)' : r.offset_confidence ? ' (auto, confianza ' + (+r.offset_confidence).toFixed(1) + ')' : ''} · ${(r.emphasis || []).length} reacciones destacadas</small>
      <div class="row"><label>Desfase<input type="number" step="0.05" data-k="offset" value="${(+r.offset || 0).toFixed(2)}"></label>
        <label>Diseño<select data-k="layout">${['smart', 'pip', 'split', 'circle'].map((l) => `<option ${l === r.layout ? 'selected' : ''} value="${l}">${{ smart: 'Inteligente', pip: 'Cámara pequeña', split: 'Dividida', circle: 'Redonda' }[l]}</option>`).join('')}</select></label>
        <label>Formato<select data-k="format"><option value="9x16" ${r.format === '9x16' ? 'selected' : ''}>9:16</option><option value="16x9" ${r.format === '16x9' ? 'selected' : ''}>16:9</option></select></label>
        <label>Desde (s)<input type="number" step="0.5" data-k="start" value="${r.start > 0 ? r.start : ''}"></label><label>Hasta (s)<input type="number" step="0.5" data-k="end" value="${r.end > 0 ? r.end : ''}"></label></div>
      <div class="row"><button class="btn primary" data-a="go">Volver a componer</button><button class="btn" data-a="open">Abrir</button></div></div></div>`; }).join('') || '<p class="muted small">Aún no hay reacciones compuestas.</p>';
  $$('#rpList .rp').forEach((el) => {
    el.querySelector('[data-a=open]').onclick = () => openEditor(el.dataset.id);
    el.querySelector('[data-a=go]').onclick = async () => {
      const body = { project: el.dataset.id };
      el.querySelectorAll('[data-k]').forEach((i) => { if (i.value !== '') body[i.dataset.k] = i.type === 'number' ? +i.value : i.value; });
      try { await api('/api/react', { method: 'POST', body }); toast('Volviendo a componer…', 4000); } catch (e) { toast(e.message, 6000); }
    };
  });
}
$$('#rsTabs button').forEach((b) => b.addEventListener('click', () => { if (b.dataset.rt === 'post') rpRender(); }));

// ---------- v0.5.1: VIRAL MOMENTS DIRECTOR ----------
// Los gestos dirigen los efectos de los momentos que detecta la IA; se registran y se reconstruyen en el clip.
const FX = {
  impact_zoom: { l: 'Zoom de impacto', d: 0.7 }, reaction_highlight: { l: 'Destacar la reacción', d: 2.5 }, cam_bigger: { l: 'Ampliar cámara', d: 3 },
  cam_smaller: { l: 'Reducir cámara', d: 3 }, split: { l: 'Pantalla dividida', d: 3 }, freeze: { l: 'Congelar imagen', d: 1 }, flash: { l: 'Destello', d: 0.4 },
  glitch: { l: 'Glitch', d: 0.8 }, slide_h: { l: 'Transición lateral', d: 0.45 }, slide_v: { l: 'Transición vertical', d: 0.45 }, spin: { l: 'Giro', d: 0.7 },
  intro: { l: 'Efecto de entrada', d: 0.8 }, outro: { l: 'Efecto de salida', d: 1 },
};
const VMD_KEYS = ['open_palm', 'point', 'two', 'three', 'four', 'thumbs_up', 'thumbs_down', 'fist', 'pinch', 'swipe_left', 'swipe_right', 'swipe_up', 'swipe_down', 'spread', 'squeeze', 'hands_apart', 'hands_closer'];
const VMD_GL = { ...G_LABEL, hands_apart: 'Separar las manos', hands_closer: 'Acercar las manos', panel: 'Panel' };
const VMD = { cfg: null, fxSeen: 0, hist: [], clip: null, rows: [], pi: 0, watch: null };
const fxLabel = (t) => t === 'none' ? 'Nada' : t === 'undo' ? 'Deshacer el último efecto' : t?.startsWith('preset:') ? 'Preset · ' + t.slice(7) : FX[t]?.l || t;

function vmdTargets(sel) {
  const presets = (VMD.cfg?.presets || []).map((p) => 'preset:' + p.name);
  return ['none', 'undo', ...Object.keys(FX), ...presets].map((t) => `<option value="${esc(t)}" ${t === sel ? 'selected' : ''}>${esc(fxLabel(t))}</option>`).join('');
}
function vmdLoad() {
  if (!RS.cfg) return;
  VMD.cfg = JSON.parse(JSON.stringify(RS.cfg.vmd || {}));
  const v = VMD.cfg;
  v.map ||= {}; v.fx ||= {}; v.presets ||= [];
  $('#vmdOn').checked = (v.mode || 'momentos') !== 'control';
  $('#vmdWin').value = v.window ?? 12; $('#vmdMax').value = v.max_window ?? 25;
  $('#vmdMap').innerHTML = VMD_KEYS.map((g) => `<div class="mrow"><span>${esc(VMD_GL[g] || g)}</span><select data-vg="${g}">${vmdTargets(v.map[g] || 'none')}</select></div>`).join('');
  $('#vmdLib').innerHTML = Object.entries(FX).map(([k, f]) => {
    const c = v.fx[k] || {};
    return `<div class="lrow" data-fx="${k}"><b>${esc(f.l)}</b><label>Duración <input type="number" min="0.1" max="10" step="0.05" data-k="dur" value="${c.dur ?? f.d}"> s</label>
      <label>Intensidad <input type="range" min="0.2" max="2" step="0.1" data-k="intensity" value="${c.intensity ?? 1}"></label><button class="btn ghost" data-try="${k}">Probar</button></div>`;
  }).join('');
  $$('#vmdLib [data-try]').forEach((b) => (b.onclick = () => vmdTry(b.dataset.try)));
  vmdPresetsRender();
}
function vmdReadForm() {
  const v = VMD.cfg;
  v.mode = $('#vmdOn').checked ? 'momentos' : 'control';
  v.window = +$('#vmdWin').value || 12; v.max_window = Math.max(v.window, +$('#vmdMax').value || 25);
  $$('#vmdMap [data-vg]').forEach((s) => (v.map[s.dataset.vg] = s.value));
  $$('#vmdLib .lrow').forEach((r) => { v.fx[r.dataset.fx] = { dur: +r.querySelector('[data-k="dur"]').value, intensity: +r.querySelector('[data-k="intensity"]').value }; });
  vmdReadSteps();
}
function vmdPresetsRender() {
  const ps = VMD.cfg.presets;
  VMD.pi = Math.min(VMD.pi, Math.max(0, ps.length - 1));
  $('#vmdPSel').innerHTML = ps.map((p, i) => `<option value="${i}" ${i === VMD.pi ? 'selected' : ''}>${esc(p.name)}</option>`).join('') || '<option>(sin presets)</option>';
  const p = ps[VMD.pi];
  $('#vmdPName').value = p?.name || '';
  const fsel = (v) => Object.entries(FX).map(([k, f]) => `<option value="${k}" ${k === v ? 'selected' : ''}>${esc(f.l)}</option>`).join('');
  $('#vmdSteps').innerHTML = p ? p.steps.map((s, i) => `<div class="mrow step" data-i="${i}"><select data-s="effect">${fsel(s.effect)}</select>
    <label>a los <input type="number" data-s="at" min="0" max="15" step="0.05" value="${s.at}"> s</label><label>dura <input type="number" data-s="dur" min="0.1" max="10" step="0.05" value="${s.dur}"> s</label>
    <label>fuerza <input type="number" data-s="intensity" min="0.2" max="2" step="0.1" value="${s.intensity ?? 1}"></label>
    <button class="btn ghost" data-up="${i}">↑</button><button class="btn ghost" data-dn="${i}">↓</button><button class="btn ghost" data-del="${i}">✕</button></div>`).join('') : '<p class="muted small">Crea un preset para encadenar efectos con un solo gesto.</p>';
  const mv = (i, j) => { vmdReadSteps(); const st = VMD.cfg.presets[VMD.pi].steps; if (j < 0 || j >= st.length) return; [st[i], st[j]] = [st[j], st[i]]; vmdPresetsRender(); };
  $$('#vmdSteps [data-up]').forEach((b) => (b.onclick = () => mv(+b.dataset.up, +b.dataset.up - 1)));
  $$('#vmdSteps [data-dn]').forEach((b) => (b.onclick = () => mv(+b.dataset.dn, +b.dataset.dn + 1)));
  $$('#vmdSteps [data-del]').forEach((b) => (b.onclick = () => { vmdReadSteps(); VMD.cfg.presets[VMD.pi].steps.splice(+b.dataset.del, 1); vmdPresetsRender(); }));
}
function vmdReadSteps() {
  const p = VMD.cfg?.presets?.[VMD.pi]; if (!p) return;
  const old = p.name, nn = $('#vmdPName').value.trim() || old;
  p.name = nn;
  p.steps = $$('#vmdSteps .step').map((r) => ({ effect: r.querySelector('[data-s="effect"]').value, at: +r.querySelector('[data-s="at"]').value,
    dur: +r.querySelector('[data-s="dur"]').value, intensity: +r.querySelector('[data-s="intensity"]').value }));
  if (old !== nn) for (const k in VMD.cfg.map) if (VMD.cfg.map[k] === 'preset:' + old) VMD.cfg.map[k] = 'preset:' + nn;
}
$('#vmdPSel').onchange = () => { vmdReadSteps(); VMD.pi = +$('#vmdPSel').value; vmdPresetsRender(); };
$('#vmdPNew').onclick = () => { vmdReadSteps(); VMD.cfg.presets.push({ name: 'Mi preset ' + (VMD.cfg.presets.length + 1), steps: [{ effect: 'impact_zoom', at: 0, dur: 0.6, intensity: 1 }, { effect: 'flash', at: 0.1, dur: 0.35, intensity: 1 }] }); VMD.pi = VMD.cfg.presets.length - 1; vmdPresetsRender(); };
$('#vmdPDel').onclick = () => { if (!VMD.cfg.presets.length) return; const n = VMD.cfg.presets[VMD.pi].name; VMD.cfg.presets.splice(VMD.pi, 1); for (const k in VMD.cfg.map) if (VMD.cfg.map[k] === 'preset:' + n) VMD.cfg.map[k] = 'none'; VMD.pi = 0; vmdPresetsRender(); };
$('#vmdStepAdd').onclick = () => { vmdReadSteps(); const p = VMD.cfg.presets[VMD.pi]; if (!p) return; const last = p.steps[p.steps.length - 1]; p.steps.push({ effect: 'flash', at: last ? +(last.at + last.dur).toFixed(2) : 0, dur: 0.4, intensity: 1 }); vmdPresetsRender(); };
$('#vmdPTest').onclick = () => { vmdReadSteps(); const p = VMD.cfg.presets[VMD.pi]; if (p) vmdTry('preset:' + p.name, p); };
$('#vmdSave').onclick = async () => {
  vmdReadForm();
  await rsSaveCfg({ vmd: VMD.cfg }, 'Director de momentos guardado');
  vmdLoad();
};
$('#vmdOn').onchange = () => { vmdReadForm(); rsSaveCfg({ vmd: VMD.cfg }, $('#vmdOn').checked ? 'Los gestos dirigen los momentos' : 'Los gestos vuelven a controlar la composición'); };
$('#vmdMark').onclick = () => rsCmd({ type: 'moment', a: 1 }).then(() => toast('Momento marcado: dirige los efectos con tus gestos'));
$('#vmdUndo').onclick = () => rsCmd({ type: 'fx_undo' });

// vista previa: animación aproximada del efecto sobre una maqueta (contenido + cámara)
function vmdAnimate(effect, delay = 0, dur) {
  setTimeout(() => {
    const el = $('#vmdPrev'); if (!el) return;
    const d = Math.max(0.2, dur || FX[effect]?.d || 0.6);
    el.style.setProperty('--d', d + 's');
    el.classList.remove('fx-' + effect); void el.offsetWidth; el.classList.add('fx-' + effect);
    $('#vmdPrevLabel').textContent = FX[effect]?.l || effect;
    clearTimeout(el._t); el._t = setTimeout(() => { el.classList.remove('fx-' + effect); $('#vmdPrevLabel').textContent = ''; }, d * 1000 + 50);
  }, delay * 1000);
}
function vmdTry(target, preset) {
  if (target.startsWith('preset:')) {
    const p = preset || (VMD.cfg?.presets || []).find((x) => 'preset:' + x.name === target);
    (p?.steps || []).forEach((s) => vmdAnimate(s.effect, s.at, s.dur));
  } else vmdAnimate(target, 0, VMD.cfg?.fx?.[target]?.dur);
  if (RS.live?.moment?.open) rsCmd({ type: 'fx', text: target }); // con un momento abierto, también queda registrado
}

function vmdUpdate(d) {
  const m = d.moment; if (!m) return;
  const b = $('#vmdBanner');
  if (b) {
    b.className = 'vmd-alert ' + (m.open ? 'open' : 'idle');
    $('#vmdBTitle').textContent = m.open ? `¡Momento detectado! · ${m.fx_count} efecto${m.fx_count === 1 ? '' : 's'}` : (m.vmd ? 'Esperando un momento' : 'Director de momentos en pausa');
    $('#vmdBSub').textContent = m.open ? `Sigue reaccionando y usa tus gestos. El clip se guarda en ${Math.ceil(m.left)} s${m.trigger === 'director' ? ' (marcado por ti)' : ''}.`
      : m.vmd ? `Momentos en esta sesión: ${m.total}. Cuando la IA detecte uno, te avisará aquí y con un sonido.` : 'Activa el control por gestos y el director de momentos para dirigir los efectos con las manos.';
    $('#vmdLevel').style.width = Math.round((m.open ? m.level : 0) * 100) + '%';
  }
  // efectos nuevos: historial + vista previa
  const fresh = (m.fx || []).filter((f) => f.id > VMD.fxSeen).sort((a, c) => a.id - c.id);
  if (fresh.length) {
    if (VMD.fxSeen) fresh.forEach((f) => vmdAnimate(f.effect));
    VMD.fxSeen = Math.max(...fresh.map((f) => f.id));
    fresh.forEach((f) => VMD.hist.unshift(f));
    VMD.hist = VMD.hist.slice(0, 30);
    $('#vmdHist').innerHTML = VMD.hist.map((f) => `<div class="hrow"><span class="t">+${f.age.toFixed(1)} s</span><b>${esc(f.label)}</b><span class="muted">${esc(VMD_GL[f.gesture] || f.gesture)}</span><span class="muted small">${esc(f.moment)}</span></div>`).join('');
  }
  const t = $('#vmdToast');
  if (t) { t.classList.toggle('hidden', !m.open || location.hash === '#studio'); $('#vmdToastTxt').textContent = m.open ? `Dirige los efectos con tus gestos · ${Math.ceil(m.left)} s` : ''; }
}

async function vmdMoments() {
  let ms = [];
  try { ms = await api('/api/director/moments'); } catch (e) { }
  const st = { guardado: 'guardado, en proceso', procesado: 'en el clip', error: 'error al procesar' };
  $('#vmdMoments').innerHTML = ms.length ? ms.slice(0, 12).map((m) => `<div class="mo"><b>${esc(m.saved || m.id)}</b> <span class="muted">${m.trigger === 'director' ? 'marcado por ti' : 'detectado por la IA'} · interés ${Math.round((m.level || 0) * 100)} % · ${esc(st[m.status] || m.status)}</span>
    <div class="chips">${(m.fx || []).map((f) => `<span>${esc(f.label || FX[f.effect]?.l || f.effect)}</span>`).join('') || '<span class="muted">sin efectos</span>'}</div>
    ${m.clip_id ? `<button class="btn ghost" data-mclip="${esc(m.clip_id)}">Abrir línea temporal</button>` : ''}</div>`).join('') : '<p class="muted small">Aún no hay momentos registrados.</p>';
  $$('#vmdMoments [data-mclip]').forEach((b) => (b.onclick = () => { $('#vmdClip').value = b.dataset.mclip; vmdClipLoad(); }));
}

// ---- línea temporal de efectos de un clip ----
async function vmdClips() {
  let clips = [];
  try { clips = await api('/api/clips'); } catch (e) { }
  const withFx = clips.filter((c) => c.director).sort((a, b) => String(b.id).localeCompare(String(a.id)));
  const others = clips.filter((c) => !c.director && c.status === 'listo').sort((a, b) => String(b.id).localeCompare(String(a.id))).slice(0, 30);
  const cur = $('#vmdClip').value;
  $('#vmdClip').innerHTML = '<option value="">(elige un clip)</option>' +
    (withFx.length ? '<optgroup label="Con efectos dirigidos">' + withFx.map((c) => `<option value="${esc(c.id)}">${esc(c.title || c.id)} · ${(c.director.fx || []).length} efectos</option>`).join('') + '</optgroup>' : '') +
    (others.length ? '<optgroup label="Otros clips (añadir efectos)">' + others.map((c) => `<option value="${esc(c.id)}">${esc(c.title || c.id)}</option>`).join('') + '</optgroup>' : '');
  if (cur) $('#vmdClip').value = cur;
}
async function vmdClipLoad() {
  const id = $('#vmdClip').value;
  if (!id) { VMD.clip = null; VMD.rows = []; vmdRowsRender(); return; }
  try { VMD.clip = await api(`/api/clips/${id}/fx`); } catch (e) { return toast(e.message, 5000); }
  VMD.rows = JSON.parse(JSON.stringify(VMD.clip.director?.fx || [])).sort((x, y) => x.t - y.t);
  vmdRowsRender();
}
function vmdRowsRender() {
  const c = VMD.clip, tl = $('#vmdTl');
  if (!c) { tl.innerHTML = ''; $('#vmdRows').innerHTML = '<p class="muted small">Elige un clip para ver y editar sus efectos.</p>'; return; }
  const a = c.start || 0, len = Math.max(1, (c.end || a + 1) - a);
  const det = c.director?.detected_at;
  tl.innerHTML = `<div class="axis"><span>0 s</span><span class="muted">tiempos del tramo original (antes de recortar silencios)</span><span>${len.toFixed(1)} s</span></div>` + (det != null ? `<i class="det" style="left:${((det - a) / len) * 100}%" title="Momento detectado"></i>` : '') +
    VMD.rows.map((f, i) => `<div class="blk ${f.enabled === false ? 'off' : ''}" style="left:${Math.max(0, ((f.t - a) / len) * 100)}%;width:${Math.max(0.8, (f.dur / len) * 100)}%;top:${(i % 4) * 22 + 18}px" title="${esc(FX[f.effect]?.l || f.effect)}">${esc(FX[f.effect]?.l || f.effect)}</div>`).join('');
  const fsel = (v) => Object.entries(FX).map(([k, f]) => `<option value="${k}" ${k === v ? 'selected' : ''}>${esc(f.l)}</option>`).join('');
  $('#vmdRows').innerHTML = VMD.rows.length ? VMD.rows.map((f, i) => `<div class="mrow frow" data-i="${i}">
    <label class="chk"><input type="checkbox" data-f="enabled" ${f.enabled === false ? '' : 'checked'}></label><select data-f="effect">${fsel(f.effect)}</select>
    <label>en <input type="number" data-f="t" step="0.05" min="0" value="${(f.t - a).toFixed(2)}"> s</label><label>dura <input type="number" data-f="dur" step="0.05" min="0.1" max="10" value="${(+f.dur).toFixed(2)}"> s</label>
    <label>fuerza <input type="number" data-f="intensity" step="0.1" min="0.2" max="2" value="${(+(f.intensity ?? 1)).toFixed(1)}"></label>
    <span class="muted small">${esc(f.gesture ? 'gesto: ' + (VMD_GL[f.gesture] || f.gesture) : '')}${f.preset ? ' · ' + esc(f.preset) : ''}</span>
    <button class="btn ghost" data-dup="${i}" title="Repetir">⧉</button><button class="btn ghost" data-rm="${i}" title="Quitar">✕</button></div>`).join('')
    : '<p class="muted small">Este clip no tiene efectos dirigidos. Añade uno con «＋ Efecto».</p>';
  $$('#vmdRows [data-dup]').forEach((b) => (b.onclick = () => { vmdReadRows(); const f = VMD.rows[+b.dataset.dup]; VMD.rows.splice(+b.dataset.dup + 1, 0, { ...f, id: '', t: f.t + f.dur, gesture: 'panel' }); vmdRowsRender(); }));
  $$('#vmdRows [data-rm]').forEach((b) => (b.onclick = () => { vmdReadRows(); VMD.rows.splice(+b.dataset.rm, 1); vmdRowsRender(); }));
  $$('#vmdRows input, #vmdRows select').forEach((el) => (el.onchange = () => { vmdReadRows(); vmdRowsRender(); }));
}
function vmdReadRows() {
  const a = VMD.clip?.start || 0;
  $$('#vmdRows .frow').forEach((r) => {
    const f = VMD.rows[+r.dataset.i]; if (!f) return;
    f.enabled = r.querySelector('[data-f="enabled"]').checked;
    f.effect = r.querySelector('[data-f="effect"]').value;
    f.label = FX[f.effect]?.l || f.effect;
    f.t = a + Math.max(0, +r.querySelector('[data-f="t"]').value);
    f.dur = +r.querySelector('[data-f="dur"]').value;
    f.intensity = +r.querySelector('[data-f="intensity"]').value;
  });
  VMD.rows.sort((x, y) => x.t - y.t);
}
$('#vmdClip').onchange = vmdClipLoad;
$('#vmdClipReload').onclick = () => vmdClips().then(vmdClipLoad);
$('#vmdRowAdd').onclick = () => {
  if (!VMD.clip) return toast('Elige un clip');
  vmdReadRows();
  const a = VMD.clip.start || 0, det = VMD.clip.director?.detected_at;
  const t = det != null ? det : a + Math.max(0, ((VMD.clip.end || a) - a) / 2);
  VMD.rows.push({ id: '', effect: 'impact_zoom', label: FX.impact_zoom.l, t, dur: 0.7, intensity: 1, enabled: true, gesture: 'panel' });
  vmdRowsRender();
};
async function vmdSend(preview) {
  if (!VMD.clip) return toast('Elige un clip');
  vmdReadRows();
  try {
    await api(`/api/clips/${VMD.clip.id}/fx`, { method: 'POST', body: { fx: VMD.rows, preview } });
    toast(preview ? 'Generando la vista previa con tus efectos…' : 'Reconstruyendo el clip con tus efectos…', 4000);
  } catch (e) { toast(e.message, 6000); }
}
$('#vmdPreview').onclick = () => vmdSend(true);
$('#vmdApply').onclick = () => vmdSend(false);

// el panel abre la pestaña con la configuración cargada
const _rsLoad = rsLoad;
rsLoad = async function () { await _rsLoad(); vmdLoad(); vmdMoments(); vmdClips(); };
const _rsUpdate = rsUpdate;
rsUpdate = function (d) { _rsUpdate(d); vmdUpdate(d); };

// aviso global de momento detectado (también fuera de AI Reaction Studio)
async function vmdWatchTick() {
  if (location.hash !== '#studio') {
    try { vmdUpdate(await api('/api/studio/live?since=4294967295')); } catch (e) { }
  }
  VMD.watch = setTimeout(vmdWatchTick, 1000);
}
vmdWatchTick();
if (location.hash === '#studio') rsLoad();

// ---------- v0.6: JARVIS HAND CONTROL ----------
// Control directo de OBS con movimientos discretos. El coordinador vive en el plugin; aquí solo se configura y se observa.
const JV_KEYS = ['move_left', 'move_right', 'move_up', 'move_down', 'roll_cw', 'roll_ccw', 'push', 'pull', 'open_palm', 'fist', 'thumbs_up', 'thumbs_down', 'point', 'two', 'three', 'four'];
const JV_KEY_L = {
  move_left: 'Mano a la izquierda', move_right: 'Mano a la derecha', move_up: 'Mano arriba (corto)', move_down: 'Mano abajo (corto)',
  roll_cw: 'Giro de muñeca →', roll_ccw: 'Giro de muñeca ←', push: 'Mano hacia la cámara', pull: 'Mano hacia atrás',
  open_palm: 'Mano abierta', fist: 'Puño', thumbs_up: 'Pulgar arriba', thumbs_down: 'Pulgar abajo', point: 'Señalar', two: 'Dos dedos', three: 'Tres dedos', four: 'Cuatro dedos',
  pinch: 'Pinza', swipe_left: 'Barrido ←', swipe_right: 'Barrido →', swipe_up: 'Barrido ↑', swipe_down: 'Barrido ↓',
};
const JV_ACT = {
  none: 'Nada', scene_next: 'Escena siguiente', scene_prev: 'Escena anterior', transition_next: 'Transición siguiente', transition_prev: 'Transición anterior',
  record_start: 'Iniciar grabación', record_stop: 'Detener grabación', record_toggle: 'Iniciar/detener grabación', record_pause: 'Pausar grabación',
  record_resume: 'Reanudar grabación', record_pause_toggle: 'Pausar/reanudar grabación', stream_start: 'Iniciar transmisión', stream_stop: 'Detener transmisión',
  stream_toggle: 'Iniciar/detener transmisión', mic_toggle: 'Micrófono: silenciar/activar', mic_mute: 'Silenciar micrófono', mic_unmute: 'Activar micrófono',
  desktop_toggle: 'Escritorio: silenciar/activar', desktop_mute: 'Silenciar escritorio', desktop_unmute: 'Activar escritorio', cam_toggle: 'Mostrar/ocultar cámara', status: 'Consultar estado',
};
const JV_ST = { 0: ['en curso', 'run'], 1: ['hecho', 'ok'], '-1': ['fallo', 'fail'], 2: ['omitido', 'skip'], 3: ['esperando', 'wait'], 4: ['cancelado', 'skip'], 5: ['práctica', 'wait'] };
const JV = { cfg: null, lists: { scenes: [], transitions: [], items: [] }, timer: null, trail: [], seen: 0 };
const jvActLabel = (a) => JV_ACT[a] || (a?.startsWith('scene:') ? 'Ir a «' + a.slice(6) + '»' : a?.startsWith('transition:') ? 'Transición «' + a.slice(11) + '»'
  : a?.startsWith('source_toggle:') ? 'Mostrar/ocultar «' + a.slice(14) + '»' : a === 'scene_select' ? 'Elegir escena' : a === 'scene' ? 'Escena' : a || '—');
function jvActions() {
  const L = JV.lists;
  return [...Object.keys(JV_ACT), ...(L.scenes || []).map((s) => 'scene:' + s.name), ...(L.transitions || []).map((t) => 'transition:' + t.name),
    ...(L.items || []).map((i) => 'source_toggle:' + i.name)];
}
const jvOpts = (sel) => jvActions().map((a) => `<option value="${esc(a)}" ${a === sel ? 'selected' : ''}>${esc(jvActLabel(a))}</option>`).join('');
const jvKeyOpts = (sel) => JV_KEYS.map((k) => `<option value="${k}" ${k === sel ? 'selected' : ''}>${esc(JV_KEY_L[k])}</option>`).join('');

async function jvLoad() {
  try { JV.cfg = await api('/api/studio/config'); } catch (e) { return; }
  try { JV.lists = await api('/api/jarvis/state'); } catch (e) { }
  const c = JV.cfg, j = c.jarvis || {};
  $('#jvOn').checked = !!c.gestures_enabled;
  $('#jvPractice').checked = !!j.practice;
  $('#jvProfile').value = c.profile || 'director';
  $('#jvSens').value = j.sensitivity ?? 1; $('#jvSensV').textContent = (+$('#jvSens').value).toFixed(2);
  $('#jvPre').value = j.pre_still ?? 0.18; $('#jvMax').value = j.move_max ?? 0.7;
  $('#jvCool').value = j.cooldown ?? 1; $('#jvCombo').value = j.combo_window ?? 0.7;
  const z = j.zone || [0, 0, 1, 1]; ['jvZ0', 'jvZ1', 'jvZ2', 'jvZ3'].forEach((id, i) => ($('#' + id).value = z[i]));
  $('#jvConfKey').innerHTML = jvKeyOpts(j.confirm_key || 'push'); $('#jvCancKey').innerHTML = jvKeyOpts(j.cancel_key || 'pull');
  $('#jvConfT').value = j.confirm_timeout ?? 4;
  $('#jvSelect').checked = j.scene_select !== false;
  const ca = (j.confirm_actions || []).map((x) => x.action);
  $('#jvConfActs').innerHTML = ['record_start', 'record_stop', 'record_pause', 'stream_start', 'stream_stop', 'mic_toggle', 'desktop_toggle', 'cam_toggle']
    .map((a) => `<label class="chk"><input type="checkbox" data-ca="${a}" ${ca.includes(a) ? 'checked' : ''}> ${esc(JV_ACT[a])}</label>`).join('');
  jvRenderMap(); jvRenderPats(); jvProfHint();
  $('#jvTestAct').innerHTML = jvOpts('status');
  $('#jvSimKey').innerHTML = jvKeyOpts('move_right');
}
function jvRenderMap() {
  const m = JV.cfg.jarvis?.map || {};
  $('#jvMap').innerHTML = JV_KEYS.map((k) => `<div class="mrow"><span>${esc(JV_KEY_L[k])}</span><select data-jk="${k}">${jvOpts(m[k] || 'none')}</select></div>`).join('');
}
function jvRenderPats() {
  const ps = JV.cfg.jarvis?.patterns || [];
  $('#jvPats').innerHTML = ps.map((p, i) => `<div class="mrow step" data-pi="${i}"><input data-pf="name" value="${esc(p.name || '')}" placeholder="Nombre">
    ${(p.steps || []).map((s, k) => `<select data-ps="${k}">${jvKeyOpts(s.key)}</select>`).join(' + ')}
    <select data-pf="action">${jvOpts(p.action)}</select><button class="btn ghost" data-padd="${i}" title="Añadir paso">＋</button><button class="btn ghost" data-pdel="${i}">✕</button></div>`).join('')
    || '<p class="muted small">Sin combinaciones.</p>';
  $$('#jvPats [data-pdel]').forEach((b) => (b.onclick = () => { jvReadPats(); JV.cfg.jarvis.patterns.splice(+b.dataset.pdel, 1); jvRenderPats(); }));
  $$('#jvPats [data-padd]').forEach((b) => (b.onclick = () => { jvReadPats(); const p = JV.cfg.jarvis.patterns[+b.dataset.padd]; if (p.steps.length < 4) p.steps.push({ key: 'move_up' }); jvRenderPats(); }));
}
function jvReadPats() {
  JV.cfg.jarvis ||= {};
  JV.cfg.jarvis.patterns = $$('#jvPats [data-pi]').map((r) => ({ name: r.querySelector('[data-pf="name"]').value.trim() || 'Combinación',
    steps: [...r.querySelectorAll('[data-ps]')].map((s) => ({ key: s.value })), action: r.querySelector('[data-pf="action"]').value }));
}
function jvProfHint() {
  const p = $('#jvProfile').value;
  $('#jvProfHint').textContent = p === 'obs' ? 'Los movimientos controlan OBS. El director de momentos no recibe ningún gesto.'
    : p === 'director' ? 'Los gestos dirigen los efectos de los clips durante los momentos detectados. OBS no recibe ningún gesto.'
    : 'Ningún gesto ejecuta nada y el reconocimiento no se usa.';
}
$('#jvProfile').onchange = () => { jvProfHint(); rsSaveCfg({ profile: $('#jvProfile').value }, 'Perfil cambiado').then(() => rsCmd({ type: 'reload' })); };
$('#jvOn').onchange = () => rsCmd({ type: 'gestures', a: $('#jvOn').checked ? 1 : 0 });
$('#jvPractice').onchange = () => { JV.cfg.jarvis ||= {}; JV.cfg.jarvis.practice = $('#jvPractice').checked; rsSaveCfg({ jarvis: JV.cfg.jarvis }, $('#jvPractice').checked ? 'Calibración: se reconoce sin ejecutar' : 'Calibración desactivada'); };
$('#jvSens').oninput = () => ($('#jvSensV').textContent = (+$('#jvSens').value).toFixed(2));
$('#jvPatAdd').onclick = () => { jvReadPats(); JV.cfg.jarvis.patterns.push({ name: 'Nueva', steps: [{ key: 'move_up' }, { key: 'move_down' }], action: 'none' }); jvRenderPats(); };
$('#jvSave').onclick = async () => {
  jvReadPats();
  const j = JV.cfg.jarvis || {};
  j.sensitivity = +$('#jvSens').value; j.pre_still = +$('#jvPre').value; j.move_max = +$('#jvMax').value;
  j.cooldown = +$('#jvCool').value; j.combo_window = +$('#jvCombo').value;
  const z = ['jvZ0', 'jvZ1', 'jvZ2', 'jvZ3'].map((id) => +$('#' + id).value);
  if (z[2] - z[0] < 0.1 || z[3] - z[1] < 0.1) return toast('La zona de control es demasiado pequeña');
  j.zone = z; j.confirm_key = $('#jvConfKey').value; j.cancel_key = $('#jvCancKey').value;
  if (j.confirm_key === j.cancel_key) return toast('Confirmar y cancelar deben ser movimientos distintos');
  j.confirm_timeout = +$('#jvConfT').value; j.scene_select = $('#jvSelect').checked;
  j.confirm_actions = $$('#jvConfActs [data-ca]').filter((c) => c.checked).map((c) => ({ action: c.dataset.ca }));
  ['stream_stop', 'record_stop'].forEach((a) => { if (!j.confirm_actions.some((x) => x.action === a)) j.confirm_actions.push({ action: a }); }); // nunca sin confirmar
  j.map = {}; $$('#jvMap [data-jk]').forEach((s) => (j.map[s.dataset.jk] = s.value));
  const used = new Set(Object.entries(j.map).filter(([, v]) => v !== 'none').map(([k]) => k));
  if (used.has(j.confirm_key) || used.has(j.cancel_key)) toast('Aviso: confirmar/cancelar también tiene una acción asignada; mientras haya algo pendiente solo confirmará o cancelará', 6000);
  await rsSaveCfg({ jarvis: j }, 'Jarvis Hand Control guardado');
  rsCmd({ type: 'reload' });
};
$('#jvTest').onclick = () => rsCmd({ type: 'jarvis_action', text: $('#jvTestAct').value }).then(() => toast('Enviado al coordinador'));
$('#jvSim').onclick = () => rsCmd({ type: 'jarvis_simulate', text: $('#jvSimKey').value });
$('#jvConfirm').onclick = () => rsCmd({ type: 'jarvis_action', text: 'confirm' });
$('#jvCancel').onclick = () => rsCmd({ type: 'jarvis_action', text: 'cancel' });

function jvUpdate(d) {
  const j = d.jarvis || {}, e = d.engine || {}, p = d.plugin || {};
  const online = !!d.online;
  const pill = $('#jvPill');
  pill.className = 'live ' + (online && j.obs_ok ? 'on' : 'off');
  pill.textContent = !online ? '● OBS desconectado' : !j.obs_ok ? '● OBS no responde' : `● ${j.profile === 'obs' ? 'Controlando OBS' : j.profile === 'director' ? 'Perfil: director de momentos' : 'Gestos desactivados'}`;
  const chip = (ok, label, val) => `<span class="chip ${ok ? 'ok' : 'bad'}"><b>${esc(label)}</b> ${esc(val)}</span>`;
  $('#jvChips').innerHTML = chip(p.gestures, 'Reconocimiento', p.gestures ? (j.practice ? 'calibración' : 'activo') : 'apagado')
    + chip(j.profile === 'obs', 'Perfil', j.profile === 'obs' ? 'control de OBS' : j.profile === 'director' ? 'director de momentos' : 'desactivado')
    + chip(online && j.obs_ok, 'OBS', !online ? 'desconectado' : j.obs_ok ? 'conectado (API nativa)' : 'no responde')
    + chip(!!p.cam_source, 'Cámara', p.cam_source || 'sin elegir')
    + chip(e.status === 'listo', 'Motor', e.status === 'listo' ? `${Math.round(e.fps)} fps · ${(+e.ms_hands).toFixed(1)} ms · CPU ${e.cpu_pct != null ? Math.round(e.cpu_pct) : '–'} % de un núcleo · ${e.mem_mb != null ? Math.round(e.mem_mb) : '–'} MB` : (e.status || 'detenido'));
  // indicador: último movimiento → acción → resultado
  $('#jvMove').textContent = j.last_move ? (JV_KEY_L[j.last_move] || j.last_move) + (j.last_move_age >= 0 ? ` · hace ${j.last_move_age.toFixed(1)} s` : '') : '—';
  const last = (j.cmds || [])[0];
  if (last) {
    const st = JV_ST[last.status] || ['', ''];
    $('#jvAct').textContent = jvActLabel(last.action) + (last.target ? ' · ' + last.target : '');
    $('#jvRes').textContent = `${st[0]} — ${last.result}${last.latency_ms ? ` · ${last.latency_ms} ms` : ''}`;
    $('#jvNow').className = 'jv-now st-' + st[1];
  }
  const waiting = j.pending || j.select_active;
  $('#jvWait').classList.toggle('hidden', !waiting);
  if (waiting) {
    const left = j.pending ? j.confirm_left : j.select_left, tot = j.pending ? (JV.cfg?.jarvis?.confirm_timeout || 4) : (JV.cfg?.jarvis?.select_timeout || 5);
    $('#jvWaitTxt').textContent = j.pending ? `¿${jvActLabel(j.pending)}? Confirma con «${JV_KEY_L[JV.cfg?.jarvis?.confirm_key || 'push']}»` : `Escena elegida: «${j.select_scene}» · confirma con «${JV_KEY_L[JV.cfg?.jarvis?.confirm_key || 'push']}»`;
    $('#jvWaitBar').style.width = Math.max(0, Math.min(100, (left / tot) * 100)) + '%';
  }
  const mute = (v) => (v === 2 ? 'no existe' : v ? 'silenciado' : 'activo');
  $('#jvObs').innerHTML = `<div><small>Grabación</small><b class="${j.rec ? (j.rec_paused ? 'warn' : 'rec') : ''}">${j.rec ? (j.rec_paused ? 'en pausa' : 'grabando') : 'detenida'}</b></div>
    <div><small>Transmisión</small><b class="${j.stream ? 'rec' : ''}">${j.stream ? 'en directo' : 'sin directo'}</b></div>
    <div><small>Escena</small><b>${esc(j.scene || '—')}${j.transitioning ? ' (en transición)' : ''}</b></div>
    <div><small>Transición</small><b>${esc(j.transition || '—')}</b></div>
    <div><small>Micrófono</small><b>${mute(j.mic_muted)}</b></div><div><small>Escritorio</small><b>${mute(j.desktop_muted)}</b></div>`;
  const sc = JV.lists.scenes || [];
  $('#jvScenes').innerHTML = sc.length ? sc.map((s) => `<span class="${s.name === j.scene ? 'on' : ''} ${s.name === j.select_scene ? 'sel' : ''}">${esc(s.name)}</span>`).join('') : '<p class="muted small">Sin datos de OBS.</p>';
  $('#jvTrans').innerHTML = (JV.lists.transitions || []).map((t) => `<span class="${t.name === j.transition ? 'on' : ''}">${esc(t.name)}</span>`).join('');
  if ((j.cmd_head || 0) !== JV.seen) {
    JV.seen = j.cmd_head;
    $('#jvLog').innerHTML = (j.cmds || []).map((c) => { const st = JV_ST[c.status] || ['', '']; return `<div class="lr st-${st[1]}"><span class="t">hace ${c.age.toFixed(0)} s</span>
      <span>${esc(JV_KEY_L[c.trigger] || c.trigger)}</span><b>${esc(jvActLabel(c.action))}${c.target ? ' · ' + esc(c.target) : ''}</b><span class="r">${esc(st[0])}: ${esc(c.result)}${c.latency_ms ? ` · ${c.latency_ms} ms` : ''}</span></div>`; }).join('') || '<p class="muted small">Todavía no hay comandos.</p>';
  }
  jvDraw(d);
}
function jvDraw(d) {
  const cv = $('#jvCanvas'); if (!cv) return;
  const g = cv.getContext('2d'), W = cv.width, H = cv.height;
  g.fillStyle = '#0b0d11'; g.fillRect(0, 0, W, H);
  const z = JV.cfg?.jarvis?.zone || [0, 0, 1, 1];
  g.strokeStyle = 'rgba(80,200,255,.6)'; g.setLineDash([6, 5]); g.strokeRect(z[0] * W, z[1] * H, (z[2] - z[0]) * W, (z[3] - z[1]) * H); g.setLineDash([]);
  const hs = d.hands || [];
  for (const h of hs) {
    const lm = h.lm || []; if (lm.length < 21) continue;
    const cx = (lm[0][0] + lm[5][0] + lm[9][0] + lm[13][0] + lm[17][0]) / 5, cy = (lm[0][1] + lm[5][1] + lm[9][1] + lm[13][1] + lm[17][1]) / 5;
    JV.trail.push([cx, cy, performance.now()]);
    g.fillStyle = 'rgba(255,255,255,.75)'; lm.forEach((p) => { g.beginPath(); g.arc(p[0] * W, p[1] * H, 2, 0, 7); g.fill(); });
  }
  const now = performance.now(); JV.trail = JV.trail.filter((p) => now - p[2] < 1200);
  g.strokeStyle = '#ffb020'; g.lineWidth = 2; g.beginPath();
  JV.trail.forEach((p, i) => (i ? g.lineTo(p[0] * W, p[1] * H) : g.moveTo(p[0] * W, p[1] * H))); g.stroke(); g.lineWidth = 1;
  if (!hs.length) { g.fillStyle = '#6b7280'; g.font = '13px system-ui'; g.fillText('Sin mano a la vista', 12, 22); }
}
async function jvTick() {
  if (location.hash !== '#jarvis') { JV.timer = null; return; }
  try { jvUpdate(await api('/api/studio/live')); } catch (e) { jvUpdate({ online: false }); }
  if (!JV._lt || performance.now() - JV._lt > 2000) { JV._lt = performance.now(); api('/api/jarvis/state').then((l) => (JV.lists = l)).catch(() => {}); }
  JV.timer = setTimeout(jvTick, 150);
}
window.addEventListener('hashchange', () => { if (location.hash === '#jarvis') { jvLoad(); if (!JV.timer) jvTick(); } });
if (location.hash === '#jarvis') { jvLoad(); jvTick(); }

// ======================================================================
// JARVIS AI: agente con voz, visión, memoria y control de OBS + Visual Core
// ======================================================================
const IA = { core: null, timer: null, cfg: null, evSeq: 0, trSeq: 0, st: null, obs: null, demo: '' };
const IA_STATE_TXT = { idle: 'Inactivo', listening: 'Escuchando', analyzing: 'Analizando', speaking: 'Hablando', executing: 'Ejecutando', alert: 'Alerta', error: 'Sin conexión / error' };
const IA_COMP = { eco: 'Eco', openai: 'IA (conexión)', obs: 'OBS', microfono: 'Micrófono', voz_privada: 'Canal privado', voz_publica: 'Canal público', voz_local: 'Voz local', presupuesto: 'Presupuesto' };
const IA_VOICES = ['marin', 'cedar', 'alloy', 'ash', 'ballad', 'coral', 'echo', 'sage', 'shimmer', 'verse'];
const IA_VC = (() => { try { return JSON.parse(localStorage.getItem('jarvis_vc') || '{}'); } catch (e) { return {}; } })();
const iaSaveVc = () => { try { localStorage.setItem('jarvis_vc', JSON.stringify(IA_VC)); } catch (e) { } };

function iaInitCore() {
  if (IA.core || !window.JarvisCore) return;
  IA.core = new JarvisCore($('#iaCore'));
  IA.core.setProfile(IA_VC.profile || 'neural');
  IA.core.setFps(IA_VC.fps || 60);
  IA.core.setQuality(IA_VC.quality || 'auto');
  IA.core.setSensitivity(IA_VC.sens || 1);
  IA.core.onStats = (s) => { $('#vcStats').textContent = `${s.fps} fps · ${s.ms} ms por fotograma · ${s.n} partículas`; };
  $('#vcProfile').value = IA_VC.profile || 'neural';
  $('#vcFps').value = String(IA_VC.fps || 60);
  $('#vcQuality').value = IA_VC.quality || 'auto';
  $('#vcSens').value = IA_VC.sens || 1;
  IA.core.start();
}

async function iaLoad() {
  iaInitCore();
  try {
    const [cfg, pers, dev, obs] = await Promise.all([api('/api/jarvis/ai/config'), api('/api/jarvis/ai/personality'), api('/api/jarvis/ai/devices'), api('/api/jarvis/state').catch(() => ({}))]);
    IA.cfg = cfg; IA.pers = pers; IA.obs = obs;
    $('#iaPers').innerHTML = Object.entries(pers.modos || {}).map(([k, m]) => `<option value="${esc(k)}">${esc(m.nombre || k)}</option>`).join('');
    $('#iaVoice').innerHTML = IA_VOICES.map((v) => `<option value="${v}">${v}${v === 'marin' || v === 'cedar' ? ' (recomendada)' : ''}</option>`).join('');
    $('#iaDev').innerHTML = `<option value="">Predeterminado de Windows</option>` + (dev.outputs || []).map((d) => `<option value="${esc(d)}">${esc(d)}</option>`).join('');
    $('#iaLocalVoice').innerHTML = `<option value="">Primera voz en español</option>` + (dev.local_voices || []).map((v) => `<option value="${esc(v.id)}">${esc(v.name)}${v.lang ? ' (' + v.lang + ')' : ''}</option>`).join('');
    const mics = (obs.audio || []).map((a) => a.name);
    $('#iaMic').innerHTML = `<option value="">Mic/Aux de OBS${obs.mic ? ' (' + esc(obs.mic) + ')' : ''}</option>` + mics.map((m) => `<option value="${esc(m)}">${esc(m)}</option>`).join('');
    $('#iaPersJson').value = JSON.stringify(pers, null, 2);
    iaFillForm();
  } catch (e) { toast('JARVIS: ' + e.message, 5000); }
  iaLoadMem(); iaLoadImp();
}

function iaFillForm() {
  const c = IA.cfg || {};
  $('#iaOn').checked = !!c.enabled;
  $('#iaPriv').checked = !!c.private?.enabled;
  $('#iaPrivVol').value = Math.round((c.private?.volume ?? 0.9) * 100);
  $('#iaPub').checked = !!c.public?.enabled;
  $('#iaPers').value = c.personality || 'companero';
  $('#iaProv').value = c.provider || 'openai';
  $('#iaModel').value = c.model || 'gpt-realtime-2.1-mini';
  $('#iaVoice').value = c.voice || 'marin';
  $('#iaSpeed').value = c.speed ?? 1;
  $('#iaBudget').value = c.budget_usd_day ?? 2;
  $('#iaWake').value = c.wake_mode || 'nombre';
  $('#iaWords').value = (c.wake_words || []).join(', ');
  $('#iaFollow').value = c.follow_up_s ?? 10;
  $('#iaMic').value = c.mic_source || '';
  $('#iaListen').checked = c.listen !== false;
  $('#iaMuted').checked = !!c.listen_when_muted;
  $('#iaBarge').checked = c.barge_in !== false;
  $('#iaEcho').checked = !!c.echo_guard;
  $('#iaDev').value = c.private?.device || '';
  $('#iaLocalVoice').value = c.local_voice || '';
  $('#iaComment').checked = c.commentary?.enabled !== false;
  $('#iaGap').value = c.commentary?.min_interval_s ?? 45;
  $('#iaVision').checked = c.vision?.enabled !== false;
  $('#iaVisionAuto').checked = !!c.vision?.auto_on_moment;
  $('#iaMemOn').checked = !!c.memory?.enabled;
  $('#iaPtt').classList.toggle('hidden', (c.wake_mode || 'nombre') !== 'pulsar');
}

async function iaSet(part, msg) {
  try { const r = await api('/api/jarvis/ai/config', { method: 'POST', body: part }); IA.cfg = r.config; iaFillForm(); if (msg) toast(msg); }
  catch (e) { toast(e.message, 5000); }
}
const iaCtl = (body) => api('/api/jarvis/ai/control', { method: 'POST', body }).catch((e) => toast(e.message, 4000));

$('#iaOn').onchange = () => { iaSet({ enabled: $('#iaOn').checked }, $('#iaOn').checked ? 'JARVIS activado' : 'JARVIS desactivado'); if (!$('#iaOn').checked) iaCtl({ action: 'stop' }); };
$('#iaConv').onclick = () => iaCtl({ action: IA.st?.conversation ? 'stop' : 'start' });
$('#iaStop').onclick = () => iaCtl({ action: 'interrupt' });
$('#iaLook').onclick = async () => { const r = await iaCtl({ action: 'look' }); if (r) toast((r.ok ? '👁 ' : '') + (r.resultado || '') + (r.tamano ? ` (${r.tamano}, ${r.kb} KB)` : '')); };
const ptt = (down) => iaCtl({ action: down ? 'ptt_down' : 'ptt_up' }).then(() => $('#iaPtt').classList.toggle('on', down));
$('#iaPtt').onpointerdown = (e) => { e.preventDefault(); ptt(true); };
$('#iaPtt').onpointerup = $('#iaPtt').onpointerleave = () => { if ($('#iaPtt').classList.contains('on')) ptt(false); };
$('#iaPriv').onchange = () => iaSet({ private: { enabled: $('#iaPriv').checked } }, $('#iaPriv').checked ? 'Canal privado activo' : 'Canal privado apagado');
$('#iaPrivVol').oninput = () => { clearTimeout(IA._vt); IA._vt = setTimeout(() => iaSet({ private: { volume: +$('#iaPrivVol').value / 100 } }), 250); };
$('#iaPub').onchange = () => iaSet({ public: { enabled: $('#iaPub').checked } }, $('#iaPub').checked ? 'Canal público: se crea la fuente «JARVIS (voz)» en el mezclador de OBS' : 'Canal público apagado');
$('#iaPers').onchange = () => iaSet({ personality: $('#iaPers').value }, 'Personalidad: ' + $('#iaPers').selectedOptions[0].textContent);
$('#iaSayForm').onsubmit = async (e) => {
  e.preventDefault();
  const t = $('#iaSay').value.trim(); if (!t) return;
  $('#iaSay').value = '';
  try { await api('/api/jarvis/ai/say', { method: 'POST', body: { text: t } }); } catch (er) { toast(er.message, 4000); }
};
$('#iaSave').onclick = () => iaSet({
  provider: $('#iaProv').value, model: $('#iaModel').value, voice: $('#iaVoice').value, speed: +$('#iaSpeed').value, budget_usd_day: +$('#iaBudget').value,
  wake_mode: $('#iaWake').value, wake_words: $('#iaWords').value.split(',').map((s) => s.trim()).filter(Boolean), follow_up_s: +$('#iaFollow').value,
  mic_source: $('#iaMic').value, listen: $('#iaListen').checked, listen_when_muted: $('#iaMuted').checked, barge_in: $('#iaBarge').checked, echo_guard: $('#iaEcho').checked,
  private: { device: $('#iaDev').value }, local_voice: $('#iaLocalVoice').value,
  commentary: { enabled: $('#iaComment').checked, min_interval_s: +$('#iaGap').value }, vision: { enabled: $('#iaVision').checked, auto_on_moment: $('#iaVisionAuto').checked },
}, 'Ajustes de JARVIS guardados');
$('#iaTestVoice').onclick = () => iaCtl({ action: 'test_voice', text: 'Hola, soy JARVIS. Esta es mi voz local de Windows, la que uso cuando no hay conexión.' });
$('#iaKeySave').onclick = async () => {
  const k = $('#iaKey').value; $('#iaKey').value = '';
  try { const r = await api('/api/jarvis/ai/key', { method: 'POST', body: { key: k, provider: $('#iaProv').value } }); toast('Clave de ' + (r.provider === 'gemini' ? 'Gemini' : 'OpenAI') + ' guardada cifrada (' + r.hint + ')'); if (IA.cfg) { IA.cfg.provider = r.provider; $('#iaProv').value = r.provider; } } catch (e) { toast(e.message, 5000); }
};
$('#iaKeyTest').onclick = async () => { $('#iaKeyInfo').textContent = 'Probando…'; const r = await api('/api/jarvis/ai/key/test', { method: 'POST' }).catch((e) => ({ message: e.message })); $('#iaKeyInfo').textContent = r.message || ''; $('#iaKeyInfo').style.color = r.ok ? 'var(--ok)' : 'var(--bad)'; };
$('#iaKeyDel').onclick = async () => { if (!confirm('¿Borrar la clave de ' + ($('#iaProv').value === 'gemini' ? 'Gemini' : 'OpenAI') + ' de este equipo?')) return; await api('/api/jarvis/ai/key', { method: 'POST', body: { clear: true } }).catch(() => { }); toast('Clave borrada'); };
$('#iaPersSave').onclick = async () => {
  let p; try { p = JSON.parse($('#iaPersJson').value); } catch (e) { return toast('El JSON no es válido: ' + e.message, 6000); }
  try { await api('/api/jarvis/ai/personality', { method: 'POST', body: p }); toast('Personalidad guardada'); iaLoad(); } catch (e) { toast(e.message, 6000); }
};
$('#iaMemOn').onchange = () => iaSet({ memory: { enabled: $('#iaMemOn').checked } }, $('#iaMemOn').checked ? 'Memoria persistente activada' : 'Memoria persistente desactivada');
$('#iaMemAll').onclick = async () => { if (!confirm('¿Borrar todos los recuerdos de JARVIS?')) return; await api('/api/jarvis/ai/memory/delete', { method: 'POST', body: { id: '*' } }); iaLoadMem(); toast('Memoria borrada'); };
$('#iaImpRefresh').onclick = iaLoadImp;
$$('#iaTabs button').forEach((b) => (b.onclick = () => {
  $$('#iaTabs button').forEach((x) => x.classList.toggle('on', x === b));
  $$('.ia-tab').forEach((t) => t.classList.toggle('hidden', t.dataset.t !== b.dataset.t));
  if (b.dataset.t === 'mem') iaLoadMem();
  if (b.dataset.t === 'mejoras') iaLoadImp();
}));
$('#vcProfile').onchange = () => { IA_VC.profile = $('#vcProfile').value; IA.core?.setProfile(IA_VC.profile); iaSaveVc(); };
$('#vcFps').onchange = () => { IA_VC.fps = +$('#vcFps').value; IA.core?.setFps(IA_VC.fps); iaSaveVc(); };
$('#vcQuality').onchange = () => { IA_VC.quality = $('#vcQuality').value; IA.core?.setQuality(IA_VC.quality); iaSaveVc(); };
$('#vcSens').oninput = () => { IA_VC.sens = +$('#vcSens').value; IA.core?.setSensitivity(IA_VC.sens); iaSaveVc(); };
$$('#vcDemo button').forEach((b) => (b.onclick = () => { IA.demo = b.dataset.s; IA.core?.setOverride(IA.demo); $$('#vcDemo button').forEach((x) => x.classList.toggle('primary', x === b)); }));

async function iaLoadMem() {
  try {
    const m = await api('/api/jarvis/ai/memory');
    const all = [...(m.items || []).map((i) => ({ ...i, p: true })), ...(m.session || []).map((i) => ({ ...i, p: false }))];
    $('#iaMemList').innerHTML = all.map((i) => `<div><span>${esc(i.texto)}</span><small>${i.p ? 'persistente' : 'solo esta sesión'} · ${esc(i.creado || '')}</small><button class="btn ghost danger" data-del="${esc(i.id)}">Borrar</button></div>`).join('') || '<p class="muted small">Sin recuerdos. Pídele «recuerda que…» o déjale proponer uno; solo guarda lo que apruebas.</p>';
    $$('#iaMemList [data-del]').forEach((b) => (b.onclick = async () => { await api('/api/jarvis/ai/memory/delete', { method: 'POST', body: { id: b.dataset.del } }); iaLoadMem(); }));
  } catch (e) { }
}
async function iaLoadImp() {
  try { const r = await api('/api/jarvis/ai/improvements'); $('#iaImp').innerHTML = r.map((i) => `<div><b>${esc(i.area)}</b> — ${esc(i.observacion)}<p>${esc(i.propuesta)}</p></div>`).join(''); } catch (e) { }
}

function iaMsg(t) {
  const d = document.createElement('div');
  if (t.role === 'user') { d.className = 'ia-msg user' + (t.para_jarvis === false ? ' ign' : ''); d.innerHTML = `<small>Tú${t.escrito ? ' (escrito)' : ''}${t.para_jarvis === false ? ' · no era para JARVIS' : ''}</small>${esc(t.text)}`; }
  else if (t.role === 'jarvis') { d.className = 'ia-msg jarvis'; d.innerHTML = `<small>JARVIS${t.local ? ' · voz local' : ''}</small>${esc(t.text)}`; }
  else if (t.role === 'tool') { d.className = 'ia-msg tool'; d.textContent = '⚙ ' + t.text; }
  else if (t.role === 'tool_result') {
    let r = {}; try { r = JSON.parse(t.text); } catch (e) { }
    const ok = r.ok !== false;
    d.className = 'ia-msg tool ' + (ok ? 'okr' : 'badr');
    d.textContent = (ok ? '✓ ' : '✗ ') + (t.tool || '') + ': ' + (r.resultado || r.mensaje || r.estado || (r.comprobaciones ? r.comprobaciones.map((c) => (c.ok ? '✓ ' : '✗ ') + c.detalle).join(' · ') : t.text.slice(0, 300)));
  } else return null;
  return d;
}

async function iaTick() {
  if (location.hash !== '#ia') { IA.timer = null; return; }
  IA.timer = setTimeout(iaTick, 110);
  let s;
  try { s = await api('/api/jarvis/ai/state'); } catch (e) { IA.core?.setReal({ state: 'error' }); $('#iaState').textContent = 'Sin conexión con el panel'; return; }
  IA.st = s;
  const micLvl = s.mic?.listening ? Math.max(0, Math.min(1, ((s.mic.db ?? -120) + 58) / 42)) : 0;
  IA.core?.setReal({ state: s.visual, mic: micLvl, speak: s.speak_level || 0 });
  $('#iaState').textContent = IA.demo ? (IA_STATE_TXT[IA.demo] + ' · demostración') : (IA_STATE_TXT[s.visual] || s.visual);
  const sub = s.visual === 'error' && s.errors?.length ? (IA_COMP[s.errors[0].component] || s.errors[0].component) + ': ' + s.errors[0].message
    : s.visual === 'executing' ? 'Herramienta: ' + (s.last?.tool || '') : s.visual === 'speaking' ? (s.last?.partial_jarvis || '').slice(-80) : '';
  $('#iaStateSub').textContent = sub;
  const pill = $('#iaPill');
  pill.className = 'live ' + (!s.enabled ? 'off' : s.errors?.length ? 'warn' : s.conversation ? 'on' : 'off');
  pill.textContent = !s.enabled ? '● Apagado' : s.conversation ? (s.mode === 'openai' ? '● Conversando' : '● Modo local') : '● En reposo';
  $('#navIa').textContent = s.conversation ? '●' : '';
  $('#iaConv').textContent = s.conversation ? 'Detener conversación' : 'Iniciar conversación';
  $('#iaConv').classList.toggle('primary', !s.conversation);
  $('#iaMode').textContent = s.mode_text || '';
  const ch = (ok, label, val) => `<span class="chip ${ok === true ? 'ok' : ok === false ? 'bad' : ''}">${label} <b>${esc(val)}</b></span>`;
  const pub = s.channels?.public || {}, priv = s.channels?.private || {};
  $('#iaChips').innerHTML = ch(s.mode === 'openai' ? true : s.key_configured ? null : false, 'IA', s.mode === 'openai' ? (s.provider === 'gemini' ? 'Gemini (gratis)' : s.model) : s.key_configured ? 'clave lista ' + (s.key_hint || '') : 'sin clave (modo local)')
    + ch(s.plugin_alive, 'OBS', s.plugin_alive ? 'conectado' : 'sin plugin')
    + ch(s.mic?.listening ? true : null, 'Micrófono', s.mic?.listening ? `${s.mic.source} · ${Math.round(s.mic.db)} dB${s.mic.muted ? ' (silenciado en OBS)' : ''}` : 'sin escuchar')
    + ch(priv.enabled ? (priv.open ? true : null) : null, 'Privado', priv.enabled ? (priv.open ? priv.device : 'listo (se abre al hablar)') : 'apagado')
    + ch(pub.enabled ? pub.present : null, 'Público', pub.enabled ? (pub.present ? `«${pub.name}» canal ${pub.channel}` : 'creando fuente…') : 'apagado')
    + ch(null, 'Hoy', '$' + (s.cost?.today_usd ?? 0).toFixed(3) + ' / $' + (s.cost?.budget_usd ?? 0));
  $('#iaPubInfo').textContent = pub.enabled && pub.present ? `En el mezclador de OBS (canal global ${pub.channel}): volumen, filtros y pistas desde OBS · ${pub.db > -100 ? Math.round(pub.db) + ' dB' : 'en silencio'}` : '';
  $('#iaErrs').innerHTML = (s.errors || []).map((e) => `<div><b>${esc(IA_COMP[e.component] || e.component)}</b>${esc(e.message)}</div>`).join('');
  $('#iaCost').textContent = `Gasto de hoy: $${(s.cost?.today_usd ?? 0).toFixed(4)} de $${s.cost?.budget_usd} · solo cuenta lo que informa la API en cada respuesta`;
  const part = [s.last?.partial_user && 'Tú: ' + s.last.partial_user, s.last?.partial_jarvis && s.visual !== 'speaking' && 'JARVIS: ' + s.last.partial_jarvis].filter(Boolean).join(' · ');
  $('#iaPartial').textContent = part;
  if (s.tr_seq > IA.trSeq) {
    const rows = await api('/api/jarvis/ai/transcript?since=' + IA.trSeq).catch(() => []);
    const box = $('#iaTr');
    if (!IA.trSeq) box.innerHTML = '';
    for (const r of rows) { const d = iaMsg(r); if (d) box.appendChild(d); IA.trSeq = Math.max(IA.trSeq, r.seq); }
    box.scrollTop = box.scrollHeight;
  }
  if (s.ev_seq > IA.evSeq) {
    const evs = await api('/api/jarvis/ai/events?since=' + IA.evSeq).catch(() => []);
    const box = $('#iaEv');
    for (const e of evs) {
      IA.evSeq = Math.max(IA.evSeq, e.seq);
      if (e.type === 'tool_execution_started') IA.core?.pulse('tool');
      else if (e.type === 'important_event_detected' && e.data.importance >= 3) IA.core?.pulse('alert');
      else if (e.type === 'transcript' && e.data.addressed) IA.core?.pulse('heard');
      else if (e.type === 'error' || e.type === 'connection_lost') IA.core?.pulse('error');
      const line = document.createElement('div');
      line.textContent = `${e.t.toFixed(2)}  ${e.type}  ${JSON.stringify(e.data)}`;
      box.prepend(line);
    }
    while (box.children.length > 300) box.lastChild.remove();
  }
}
window.addEventListener('hashchange', () => { if (location.hash === '#ia') { iaLoad(); if (!IA.timer) iaTick(); IA.core?.start(); } });
if (location.hash === '#ia') { iaLoad(); iaTick(); }

// ---------------- JARVIS AI · La Cabina (estudio virtual con varios presentadores) ----------------
const ST = { agents: [], timer: null };
const ST_ROLES = { director: 'Director/moderador', noticias: 'Noticias e investigación', debate: 'Debate y entretenimiento', invitado: 'Invitado', otro: 'Otro' };
const ST_AVATARS = { jarvis: 'JARVIS (metálico)', presentadora: 'Presentadora', urbano: 'Urbano', default: 'Genérico' };
const ST_LOCAL = ['Sabina', 'Raul', 'Helena', 'Laura', 'Pablo', 'Jorge', 'Dalia'];
async function stLoad() {
  try { ST.agents = await api('/api/jarvis/ai/agents'); } catch (e) { return; }
  stRender();
  const f = $('#stPrev'); if (!f.src) f.src = '/web/stage.html?preview&q=low';
}
function stRender() {
  const opt = (o, v) => Object.entries(o).map(([k, l]) => `<option value="${k}" ${k === v ? 'selected' : ''}>${esc(l)}</option>`).join('');
  const vopt = (v) => IA_VOICES.map((x) => `<option ${x === v ? 'selected' : ''}>${x}</option>`).join('');
  const lopt = (v) => `<option value="">Predeterminada</option>` + ST_LOCAL.map((x) => `<option ${x === v ? 'selected' : ''}>${x}</option>`).join('');
  $('#stAgents').innerHTML = ST.agents.map((a, i) => `<div class="st-ag" style="--c:${esc(a.color || '#888')}" data-i="${i}">
    <div class="hd"><input type="color" data-k="color" value="${esc(a.color || '#888888')}"><input type="text" data-k="nombre" value="${esc(a.nombre || '')}" ${a.id === 'jarvis' ? 'title="JARVIS es el director"' : ''}>
      ${a.id === 'jarvis' ? '' : `<button class="btn ghost danger" data-del="${i}" title="Quitar">✕</button>`}</div>
    <div class="two"><label class="small">Función<input type="text" data-k="funcion" value="${esc(a.funcion || '')}"></label><label class="small">Rol<select data-k="rol">${opt(ST_ROLES, a.rol)}</select></label></div>
    <div class="two"><label class="small">Voz (OpenAI)<select data-k="voz">${vopt(a.voz)}</select></label><label class="small">Voz local<select data-k="voz_local">${lopt(a.voz_local)}</select></label></div>
    <div class="two"><label class="small">Avatar<select data-k="avatar">${opt(ST_AVATARS, a.avatar)}</select></label><label class="small">Volumen<input type="range" min="0" max="200" data-k="volumen" value="${Math.round((a.volumen ?? 1) * 100)}"></label></div>
    <div class="row wrap"><label class="small"><input type="checkbox" data-k="visible" ${a.visible !== false ? 'checked' : ''}> En el estudio</label><label class="small"><input type="checkbox" data-k="silenciado" ${a.silenciado ? 'checked' : ''}> Silenciado</label></div>
    <label class="small">Personalidad e instrucciones<textarea data-k="instrucciones">${esc(a.instrucciones || '')}</textarea></label>
    <label class="small">Saludo (prueba de voces)<input type="text" data-k="saludo" value="${esc(a.saludo || '')}"></label>
    <div class="lv"><span>Voz</span><i><b data-lv="${esc(a.id)}"></b></i><span data-src="${esc(a.id)}"></span></div>
  </div>`).join('');
  $$('#stAgents [data-del]').forEach((b) => (b.onclick = () => { stRead(); ST.agents.splice(+b.dataset.del, 1); stRender(); }));
  $('#stCam').innerHTML = `<option value="auto">Automática (sigue a quien habla)</option><option value="general">Plano general</option><option value="todos">Toda la mesa</option>`
    + ST.agents.map((a) => `<option value="agente:${esc(a.id)}">Primer plano: ${esc(a.nombre)}</option>`).join('') + `<option value="dos">Dos presentadores</option><option value="usuario">Tu puesto</option><option value="pantalla">Pantalla gigante</option>`;
}
function stRead() {
  $$('#stAgents .st-ag').forEach((d) => {
    const a = ST.agents[+d.dataset.i];
    d.querySelectorAll('[data-k]').forEach((el) => {
      const k = el.dataset.k;
      a[k] = el.type === 'checkbox' ? el.checked : k === 'volumen' ? +el.value / 100 : el.value;
    });
  });
}
$('#stAdd').onclick = () => { stRead(); if (ST.agents.length >= 6) return toast('Máximo 6 participantes en esta versión'); ST.agents.push({ nombre: 'Invitado ' + ST.agents.length, funcion: 'Invitado', rol: 'invitado', voz: 'sage', voz_local: 'Sabina', color: '#3ddc97', avatar: 'default', instrucciones: 'Eres un invitado del programa: opinas con naturalidad y respondes a lo que te pregunten.', saludo: 'Hola, encantado de estar en La Cabina.', visible: true, volumen: 1 }); stRender(); };
$('#stSaveAg').onclick = async () => { stRead(); try { const r = await api('/api/jarvis/ai/agents', { method: 'POST', body: ST.agents }); ST.agents = r.agents; stRender(); toast('Presentadores guardados'); } catch (e) { toast(e.message, 5000); } };
const stCtl = async (body, ok) => { const r = await iaCtl(body); if (r) toast((r.ok === false ? 'No se pudo: ' : '') + (r.resultado || ok || '')); return r; };
$('#stSetup').onclick = () => stCtl({ action: 'studio', setup: true, enter: false });
$('#stEnter').onclick = () => stCtl({ action: 'studio', enter: true });
$('#stExit').onclick = () => stCtl({ action: 'studio', enter: false });
$('#stHello').onclick = () => stCtl({ action: 'presentation' }, 'Prueba de voces: cada presentador saluda por su fuente');
$('#stCam').onchange = () => { const v = $('#stCam').value; stCtl(v.startsWith('agente:') ? { action: 'camera', plano: 'agente', agente: v.slice(7) } : { action: 'camera', plano: v }); };
$('#stShow').onclick = () => stCtl({ action: 'show_start', tema: $('#stTopic').value || 'charla libre', modo: $('#stMode').value, turnos: +$('#stTurns').value });
$('#stShowStop').onclick = () => stCtl({ action: 'show_stop' }, 'Segmento detenido');
async function stTick() {
  if (location.hash !== '#ia' || $('.ia-tab[data-t="estudio"]').classList.contains('hidden')) { ST.timer = null; return; }
  ST.timer = setTimeout(stTick, 150);
  try {
    const [stg, stats] = await Promise.all([api('/api/jarvis/ai/stage'), api('/api/jarvis/ai/stage/stats').catch(() => ({}))]);
    for (const a of stg.agents || []) { const b = document.querySelector(`[data-lv="${a.id}"]`); if (b) b.style.width = Math.round((a.level || 0) * 100) + '%'; }
    const chans = (IA.st?.channels?.agents) || [];
    for (const a of ST.agents) { const s = document.querySelector(`[data-src="${a.id}"]`); const c = chans.find((x) => x.ch === a.ch); if (s) s.textContent = c ? `OBS: «${c.name}»` : 'sin fuente en OBS'; }
    $('#stShowInfo').textContent = stg.show?.active ? `En el aire: ${stg.show.turns}/${stg.show.max_turns} intervenciones${stg.show.paused ? ' · pausado (hablas tú)' : ''}` : '';
    $('#stStats').textContent = stats.fps ? `Estudio en OBS: ${stats.fps} fps · ${stats.ms} ms por fotograma · ${stats.w}x${stats.h} · calidad ${stats.quality}` : 'El estudio todavía no se ha abierto en OBS (Preparar escena)';
  } catch (e) { }
}
$$('#iaTabs button').forEach((b) => b.addEventListener('click', () => { if (b.dataset.t === 'estudio') { stLoad(); if (!ST.timer) stTick(); } }));

// ======================================================================
// Producción en vivo: Director en Vivo, botonera de memes/sonidos y modo vertical
// ======================================================================
const LV = { cfg: {}, lib: null, timer: null, st: {} };
const LV_ROLES = [['juego', 'Juego/Contenido'], ['camara', 'Cámara'], ['charla', 'Charla'], ['pausa', 'Pausa']];
const lvAction = (text) => api('/api/studio/cmd', { method: 'POST', body: { type: 'jarvis_action', text } });
async function lvSaveCfg(part, msg) {
  try { const r = await api('/api/live/config', { method: 'POST', body: part }); LV.cfg = r.config; if (msg) toast(msg); } catch (e) { toast(e.message); }
}
function lvFill() {
  const c = LV.cfg;
  $('#lvOn').checked = !!c.enabled;
  $('#lvMode').value = c.mode || 'ensayo';
  $('#lvProfile').value = c.profile || 'videojuegos';
  $('#lvMemes').checked = c.memes !== false; $('#lvSounds').checked = c.sounds !== false; $('#lvReact').checked = c.reactions !== false;
  $('#lvMinShot').value = c.min_shot_s ?? 5; $('#lvManual').value = c.manual_pause_s ?? 30; $('#lvTalk').value = c.talk_to_cam_s ?? 6;
  $('#lvIdle').value = c.idle_pause_s ?? 45; $('#lvMemeCd').value = c.meme_cooldown_s ?? 45; $('#lvSoundCd').value = c.sound_cooldown_s ?? 20;
  $('#lvCorner').value = c.meme_corner || 'tr'; $('#lvVol').value = c.volume ?? 0.8;
  $('#lvHideSelf').checked = c.hide_self !== false;
  $('#fxIntro').checked = c.fx_intro !== false; $('#fxTrans').checked = c.fx_trans !== false;
  $('#fxIntroText').value = c.fx_intro_text || ''; $('#fxIntroSub').value = c.fx_intro_sub || ''; $('#fxOutro').value = c.fx_outro_text || '';
  $('#fxStyle').value = c.fx_trans_style || 'auto'; $('#fxMs').value = c.fx_trans_ms ?? 800;
  $('#fxC1').value = c.fx_color || '#7c5cff'; $('#fxC2').value = c.fx_color2 || '#ff3d7f';
}
function lvBoard() {
  const L = LV.lib; if (!L) return;
  const tags = [...new Set([...Object.keys(L.memes || {}), ...Object.keys(L.sonidos || {})])].sort();
  $('#lvBoard').innerHTML = tags.map((t) => {
    const m = (L.memes[t] || []).length, s = (L.sonidos[t] || []).length;
    return `<div class="lv-tag"><span>${esc(t)}</span><button class="btn" data-k="meme" data-t="${esc(t)}" ${m ? '' : 'disabled'} title="${m} meme(s)">🖼 ${m}</button><button class="btn" data-k="sound" data-t="${esc(t)}" ${s ? '' : 'disabled'} title="${s} sonido(s)">🔊 ${s}</button></div>`;
  }).join('');
  const nm = Object.values(L.memes || {}).reduce((a, x) => a + x.length, 0), ns = Object.values(L.sonidos || {}).reduce((a, x) => a + x.length, 0);
  $('#lvLibInfo').textContent = `${nm} meme(s) · ${ns} sonido(s) en ${L.root}`;
  $$('#lvBoard button').forEach((b) => (b.onclick = async () => {
    try { const it = await api('/api/live/fire', { method: 'POST', body: { kind: b.dataset.k, tag: b.dataset.t } }); toast(it.url ? `${b.dataset.k === 'meme' ? 'Meme' : 'Sonido'}: ${it.file}` : it.note); } catch (e) { toast(e.message); }
  }));
}
async function lvLoad() {
  try { LV.cfg = await api('/api/live/config'); } catch (e) { LV.cfg = {}; }
  lvFill();
  try { LV.lib = await api('/api/live/library'); lvBoard(); } catch (e) {}
}
function lvUpdate(s) {
  LV.st = s;
  const on = !!s.enabled, online = !!s.online;
  const pill = $('#lvPill');
  pill.className = 'live ' + (on && online && s.live ? 'on' : 'off');
  pill.textContent = !online ? '● OBS sin conexión' : !on ? '● Apagado' : s.live ? (s.mode === 'activo' ? '● Dirigiendo en directo' : '● Ensayo en directo') : (s.mode === 'activo' ? '● Listo: espera a que grabes o transmitas' : '● Ensayo: espera a que grabes o transmitas');
  $('#navLv').textContent = on && s.live ? '●' : '';
  const roleName = (LV_ROLES.find((r) => r[0] === s.role) || [0, 'Sin rol'])[1];
  $('#lvRole').textContent = online ? roleName : '—';
  $('#lvScene').textContent = s.scene ? '«' + s.scene + '»' : '';
  const g = s.signals || {};
  $('#lvSig').innerHTML = online ? [
    (g.talking ? '🎙 hablas' : '🎙 callado') + (g.mic_db !== undefined ? ` <span class="muted">(${Math.round(g.mic_db)} dB, ruido ${Math.round(g.mic_floor_db ?? -60)})</span>` : ''),
    `🎮 contenido ${Math.round((g.content || 0) * 100)} %`,
    g.vision ? (g.face ? `🙂 cara${g.smile > 0.5 ? ' · sonríes' : ''}${g.surprise > 0.45 ? ' · sorpresa' : ''}` : '🙂 sin cara') : '📷 sin visión (solo audio)',
  ].join(' · ') : '';
  const m = s.metrics || {};
  $('#lvState').textContent = online ? `${s.vertical ? 'Marco vertical 9:16' : 'Horizontal'}${s.aitum ? ' · Aitum Vertical instalado' : ''}${s.manual_left > 0 ? ` · cedido ${Math.ceil(s.manual_left)} s` : ''} · ${m.switches || 0} cambios · ${m.memes || 0} memes · ${m.sounds || 0} sonidos` : '';
  const roles = s.roles || {};
  $('#lvRoles').innerHTML = LV_ROLES.map(([k, n]) => {
    const r = roles[k] || {};
    return `<div class="lv-role ${s.role === k ? 'on' : ''}"><b>${n}</b><span class="small ${r.exists ? 'muted' : 'miss'}" title="${esc(r.scene || '')}">${r.exists ? esc(r.scene) : 'Falta la escena'}</span><button class="btn" data-r="${k}" ${r.exists ? '' : 'disabled'}>Poner</button></div>`;
  }).join('');
  $$('#lvRoles button').forEach((b) => (b.onclick = async () => { try { await lvAction('live_role:' + b.dataset.r); } catch (e) { toast(e.message); } }));
  if ($('#lvVert')) $('#lvVert').textContent = s.vertical ? 'Volver a horizontal 16:9' : 'Marco vertical 9:16';
  const log = s.log || [], now = s.now || 0;
  $('#lvLog').innerHTML = log.length ? log.map((e) => {
    const ago = Math.max(0, Math.round(now - e.t));
    return `<div><time>${ago < 60 ? ago + ' s' : Math.round(ago / 60) + ' min'}</time>${esc(e.text)}</div>`;
  }).join('') : '<div class="muted">Sin decisiones todavía. Activa el Director y empieza a grabar o transmitir.</div>';
}
async function lvTick() {
  if (location.hash !== '#produccion') { LV.timer = null; return; }
  try { lvUpdate(await api('/api/live/state')); } catch (e) { lvUpdate({ online: false }); }
  LV.timer = setTimeout(lvTick, 600);
}
$('#lvOn').onchange = () => lvSaveCfg({ enabled: $('#lvOn').checked }, $('#lvOn').checked ? 'Director en Vivo activado' : 'Director en Vivo desactivado');
$('#lvMode').onchange = () => lvSaveCfg({ mode: $('#lvMode').value }, $('#lvMode').value === 'activo' ? 'Modo activo: cambiará OBS mientras grabas o transmites' : 'Modo ensayo: solo registra');
$('#lvProfile').onchange = () => lvSaveCfg({ profile: $('#lvProfile').value }, 'Tipo de contenido guardado');
$('#lvSave').onclick = () => lvSaveCfg({
  memes: $('#lvMemes').checked, sounds: $('#lvSounds').checked, reactions: $('#lvReact').checked,
  min_shot_s: +$('#lvMinShot').value, manual_pause_s: +$('#lvManual').value, talk_to_cam_s: +$('#lvTalk').value,
  idle_pause_s: +$('#lvIdle').value, meme_cooldown_s: +$('#lvMemeCd').value, sound_cooldown_s: +$('#lvSoundCd').value,
  meme_corner: $('#lvCorner').value, volume: +$('#lvVol').value,
}, 'Ajustes guardados');
$('#lvPrepare').onclick = async () => {
  try { await lvAction(LV.st.vertical ? 'live_prepare_vertical' : 'live_prepare'); $('#lvActMsg').textContent = 'Preparando escenas… (resultado en el registro)'; } catch (e) { toast(e.message); }
};
if ($('#lvVert')) $('#lvVert').onclick = async () => {
  const toV = !LV.st.vertical;
  if (!confirm(toV ? 'OBS pasará a un marco vertical 1080×1920 con su propia colección de escenas («AIVC Vertical»). Ahí colocas tus elementos como quieras; tus escenas horizontales no se tocan. El búfer de clips se pausa un instante. ¿Seguir?'
                   : 'OBS volverá a tu lienzo horizontal y a tu colección de escenas de antes. ¿Seguir?')) return;
  try { await lvAction(toV ? 'vertical_on' : 'vertical_off'); $('#lvActMsg').textContent = toV ? 'Pasando al marco vertical… (resultado en el registro)' : 'Volviendo a horizontal…'; } catch (e) { toast(e.message); }
};
$('#lvOverlayAll').onclick = async () => { try { await lvAction('live_overlay_all'); $('#lvActMsg').textContent = 'Capa de efectos añadida (mira el registro)'; } catch (e) { toast(e.message); } };
$('#lvFinish').onclick = async () => {
  if (!confirm('Se mostrará el cierre y, a los 3,6 s, OBS detendrá la grabación o la transmisión. ¿Terminar ahora?')) return;
  try { await lvAction('live_finish'); toast('Cierre en marcha'); } catch (e) { toast(e.message); }
};
const fxRead = () => ({
  fx_intro: $('#fxIntro').checked, fx_trans: $('#fxTrans').checked, fx_intro_text: $('#fxIntroText').value.trim(), fx_intro_sub: $('#fxIntroSub').value.trim(),
  fx_outro_text: $('#fxOutro').value.trim(), fx_trans_style: $('#fxStyle').value, fx_trans_ms: +$('#fxMs').value, fx_color: $('#fxC1').value, fx_color2: $('#fxC2').value,
});
$('#fxSave').onclick = () => lvSaveCfg(fxRead(), 'Efectos guardados');
$('#lvHideSelf').onchange = () => lvSaveCfg({ hide_self: $('#lvHideSelf').checked }, $('#lvHideSelf').checked ? 'OBS ya no sale en sus propias capturas' : 'OBS vuelve a verse en las capturas');
$$('[data-fx]').forEach((b) => (b.onclick = async () => {
  await lvSaveCfg(fxRead());
  const k = b.dataset.fx, st = k === 'sel' ? ($('#fxStyle').value === 'auto' ? 'barrido' : $('#fxStyle').value) : k;
  try { await lvAction('live_fx_test:' + st); toast('Mira la vista previa de OBS'); } catch (e) { toast(e.message); }
}));
$('#lvOpenLib').onclick = () => api('/api/live/open', { method: 'POST', body: {} }).catch((e) => toast(e.message));
window.addEventListener('hashchange', () => { if (location.hash === '#produccion') { lvLoad(); if (!LV.timer) lvTick(); } });
if (location.hash === '#produccion') { lvLoad(); lvTick(); }


// ======================================================================
// Render PRO (bajo demanda) y Espacio (limpieza de vídeos)
// ======================================================================
const RP = { sel: '', src: null, timer: null };
const fmtMB = (b) => b >= 1073741824 ? (b / 1073741824).toFixed(1) + ' GB' : Math.round(b / 1048576) + ' MB';
const fmtDate = (t) => t ? new Date(t * 1000).toLocaleString('es', { day: '2-digit', month: 'short', hour: '2-digit', minute: '2-digit' }) : '';
function rpSelect(p) { RP.sel = p; $('#rpSel').textContent = p ? baseName(p) : 'Ningún vídeo elegido'; $('#rpGo').disabled = !p; $$('#rpList .rp-it').forEach((d) => d.classList.toggle('on', d.dataset.p === p)); }
async function rpLoad() {
  try { RP.src = await api('/api/render/sources'); } catch (e) { return; }
  const S = RP.src;
  $('#rpRecDir').textContent = S.rec_dir ? 'Grabaciones de OBS: ' + S.rec_dir : 'Abre OBS para ver tus grabaciones aquí';
  $('#rpOut').textContent = S.outdir;
  const set = S.settings || {}, pr = set.preset || {};
  $('#rpAsk').checked = set.ask_after_record !== false;
  if (!RP.filled && pr.quality) {
    RP.filled = true;
    $('#rpQ').value = pr.quality; $('#rpCodec').value = pr.codec || 'hevc'; $('#rpRes').value = pr.resolution || 'auto'; $('#rpColor').value = pr.color || 'auto';
    $('#rpSharp').value = pr.sharpen ?? 0.5; $('#rpFps').value = pr.fps ?? 0; $('#rpCleanA').checked = pr.clean_audio !== false; $('#rpLoud').checked = pr.loudnorm !== false;
    $('#rpDen').checked = pr.video_denoise !== false; $('#rpFlick').checked = !!pr.deflicker;
  }
  const it = (x, k) => `<div class="rp-it" data-p="${esc(x.path)}"><b>${k}</b><span>${esc(x.name)}</span><small>${fmtMB(x.bytes)} · ${fmtDate(x.mtime)}</small></div>`;
  const rows = [...(S.recordings || []).map((x) => it(x, '🎬')), ...(S.clips || []).slice(0, 15).map((x) => it(x, '✂'))];
  $('#rpList').innerHTML = rows.length ? rows.join('') : '<p class="muted small">No hay grabaciones ni clips todavía. Usa «Elegir archivo…».</p>';
  $$('#rpList .rp-it').forEach((d) => (d.onclick = () => rpSelect(d.dataset.p)));
  rpSelect(RP.sel);
}
function rpJobs() {
  const js = (status.jobs || []).filter((j) => j.kind === 'render');
  $('#navRender').textContent = js.filter((j) => !['listo', 'error'].includes(j.status)).length || '';
  if (!js.length) return;
  $('#rpJobs').innerHTML = js.map((j) => {
    const p = (j.detail || '').split(' · ').pop();
    return `<div class="rp-job ${j.status}"><b>${esc(j.label.replace('Render PRO · ', ''))}</b><div class="bar"><i style="width:${Math.round((j.progress || 0) * 100)}%"></i></div>
      <small>${esc(j.status)} · ${esc(j.detail || '')}</small>${j.status === 'listo' ? `<button class="btn" data-rev="${esc(p)}">Mostrar en la carpeta</button>` : ''}</div>`;
  }).join('');
  $$('#rpJobs [data-rev]').forEach((b) => (b.onclick = () => api('/api/render/reveal', { method: 'POST', body: { path: b.dataset.rev } }).catch((e) => toast(e.message))));
}
async function rpTick() {
  if (location.hash !== '#render') { RP.timer = null; return; }
  try { status = await api('/api/status'); rpJobs(); } catch (e) {}
  RP.timer = setTimeout(rpTick, 1000);
}
$('#rpPick').onclick = async () => { const r = await api('/api/render/pick-file', { method: 'POST', body: {} }).catch(() => ({})); if (r.path) rpSelect(r.path); };
$('#rpOutPick').onclick = async () => { const r = await api('/api/render/pick-folder', { method: 'POST', body: {} }).catch(() => ({})); if (r.path) $('#rpOut').textContent = r.path; };
$('#rpGo').onclick = async () => {
  if (!RP.sel) return;
  const preset = { quality: $('#rpQ').value, codec: $('#rpCodec').value, resolution: $('#rpRes').value, color: $('#rpColor').value, sharpen: +$('#rpSharp').value,
    fps: +$('#rpFps').value, clean_audio: $('#rpCleanA').checked, loudnorm: $('#rpLoud').checked, video_denoise: $('#rpDen').checked, deflicker: $('#rpFlick').checked };
  try { await api('/api/render/start', { method: 'POST', body: { input: RP.sel, outdir: $('#rpOut').textContent, preset } }); toast('Render PRO en marcha: puedes seguir grabando'); } catch (e) { toast(e.message); }
};
$('#rpAsk').onchange = () => api('/api/render/settings', { method: 'POST', body: { ask_after_record: $('#rpAsk').checked } })
  .then(() => toast($('#rpAsk').checked ? 'Te preguntaré al terminar cada grabación' : 'Ya no preguntaré al terminar de grabar')).catch((e) => toast(e.message));
window.addEventListener('hashchange', () => { if (location.hash === '#render') { rpLoad(); if (!RP.timer) rpTick(); } });
if (location.hash === '#render') { rpLoad(); rpTick(); }

const SP = { u: null, marked: new Set(['buffer']) };
async function spLoad() {
  try { SP.u = await api('/api/space/usage'); } catch (e) { return; }
  const U = SP.u;
  $('#spDisk').textContent = U.disk_total ? `Libre ${fmtMB(U.disk_free)} de ${fmtMB(U.disk_total)}` : '—';
  $('#spDisk').className = 'live ' + (U.disk_total && U.disk_free / U.disk_total < 0.1 ? 'on' : 'off');
  const max = Math.max(1, ...U.categories.map((c) => c.bytes));
  $('#spCats').innerHTML = U.categories.map((c) => `<label class="sp-cat"><input type="checkbox" data-c="${c.id}" ${SP.marked.has(c.id) ? 'checked' : ''}>
    <div><b>${esc(c.label)}</b><small>${c.files} ${c.id === 'clips' ? 'clip(s)' : 'vídeo(s)'} · ${fmtMB(c.bytes)}${c.oldest ? ' · el más antiguo: ' + fmtDate(c.oldest) : ''}</small>
    <div class="bar"><i style="width:${Math.round(c.bytes / max * 100)}%"></i></div></div><button class="btn ghost" data-open="${c.id}" title="${esc(c.dir)}">Abrir</button></label>`).join('')
    + (U.rec_dir_known ? '' : '<p class="small muted">Las grabaciones de OBS aparecerán cuando OBS esté abierto.</p>');
  $$('#spCats [data-c]').forEach((i) => (i.onchange = () => { i.checked ? SP.marked.add(i.dataset.c) : SP.marked.delete(i.dataset.c); }));
  $$('#spCats [data-open]').forEach((b) => (b.onclick = (e) => { e.preventDefault(); api('/api/space/open', { method: 'POST', body: { id: b.dataset.open } }).catch((x) => toast(x.message)); }));
  const C = U.cleanup || {};
  $('#spAuto').checked = !!C.auto; $('#spDays').value = C.older_days ?? 14; $('#spGb').value = C.max_gb ?? 0; $('#spAutoPerm').checked = !!C.permanent;
  const ac = new Set(C.categories || ['buffer']);
  $('#spAutoCats').innerHTML = U.categories.map((c) => `<label class="small"><input type="checkbox" data-ac="${c.id}" ${ac.has(c.id) ? 'checked' : ''}> ${esc(c.label)}</label>`).join('');
  $('#spAutoInfo').textContent = C.last_run ? `Última limpieza: ${fmtDate(C.last_run)} · ${C.last_result}` : '';
  $('#navSpace').textContent = U.disk_total && U.disk_free / U.disk_total < 0.1 ? '!' : '';
}
$('#spClean').onclick = async () => {
  const cats = [...SP.marked];
  if (!cats.length) return toast('Marca qué tipo de vídeos quieres borrar');
  const body = { categories: cats, older_days: +$('#spWhen').value, permanent: $('#spPerm').checked };
  let sim;
  try { sim = await api('/api/space/clean', { method: 'POST', body: { ...body, dry_run: true } }); } catch (e) { return toast(e.message); }
  if (!sim.count) return toast('No hay nada que borrar con esa selección');
  const names = cats.map((c) => (SP.u.categories.find((x) => x.id === c) || {}).label).join(', ');
  if (!confirm(`Se ${body.permanent ? 'BORRARÁN DEFINITIVAMENTE' : 'moverán a la Papelera'} ${sim.count} elemento(s), ${fmtMB(sim.freed_bytes)}, de: ${names}.` +
               `${body.permanent ? '\n\nNo se podrán recuperar.' : ''}\nLos archivos que se están escribiendo ahora se saltan. ¿Seguir?`)) return;
  try {
    const r = await api('/api/space/clean', { method: 'POST', body: { ...body, dry_run: false, confirm: true } });
    $('#spMsg').textContent = `${r.deleted.length} elemento(s), ${fmtMB(r.freed_bytes)} ${r.permanent ? 'borrados' : 'a la Papelera'}${r.failed.length ? ` · ${r.failed.length} omitidos (en uso)` : ''}`;
    spLoad();
  } catch (e) { toast(e.message); }
};
$('#spAutoSave').onclick = async () => {
  const body = { auto: $('#spAuto').checked, older_days: +$('#spDays').value, max_gb: +$('#spGb').value, permanent: $('#spAutoPerm').checked,
    categories: $$('#spAutoCats [data-ac]').filter((i) => i.checked).map((i) => i.dataset.ac) };
  if (body.auto && body.categories.includes('recordings') && !confirm('La limpieza automática también borrará grabaciones de OBS antiguas. ¿Seguro?')) return;
  try { await api('/api/space/auto', { method: 'POST', body }); toast(body.auto ? 'Limpieza automática activada' : 'Limpieza automática desactivada'); spLoad(); } catch (e) { toast(e.message); }
};
window.addEventListener('hashchange', () => { if (location.hash === '#espacio') spLoad(); });
if (location.hash === '#espacio') spLoad();


// ======================================================================
// Lienzo vertical 9:16 (segundo lienzo de OBS a la vez que el horizontal)
// ======================================================================
const VC = { st: null, sel: null, timer: null, pvTimer: null, pvPing: 0, drag: null, filled: false };
const vcCmd = (...parts) => api('/api/vcanvas/cmd', { method: 'POST', body: { text: parts.join('\t') } }).catch((e) => toast(e.message));
const vcScene = () => (VC.st?.scenes || []).find((x) => x.name === VC.st.current) || (VC.st?.scenes || [])[0];
const fmtT = (s) => `${Math.floor(s / 60)}:${String(s % 60).padStart(2, '0')}`;

function vcRender() {
  const S = VC.st || {};
  const on = !!S.attached; // el lienzo existe en OBS
  $('#vcPill').textContent = !S.obs ? 'OBS cerrado' : !S.available ? 'Necesita OBS 31.1+' : on ? (S.rec || S.stream ? `● ${S.rec ? 'Grabando' : ''}${S.rec && S.stream ? ' + ' : ''}${S.stream ? 'En directo' : ''}` : `Activo ${S.w}×${S.h}`) : 'Desactivado';
  $('#vcPill').className = 'live ' + (on && (S.rec || S.stream) ? 'on' : 'off');
  $('#navVc').textContent = S.rec || S.stream ? '●' : '';
  $('#vcOff').hidden = on;
  $('#vcOn').hidden = !on;
  $('#vcOffText').textContent = !S.obs ? 'Abre OBS para usar el lienzo vertical.' : !S.available ? 'Tu versión de OBS no permite lienzos adicionales: actualiza OBS a la 31.1 o posterior.' : 'Crea un lienzo 1080×1920 dentro de OBS. Tus escenas horizontales no cambian.';
  $('#vcEnable').disabled = !S.obs || !S.available;
  $('#vcAitum').textContent = S.aitum ? 'Aitum Vertical también está instalado: puedes usar uno u otro; cada uno tiene su propio lienzo.' : '';
  if (S.msg && S.msg_age >= 0 && S.msg_age < 8000) { $('#vcMsg').textContent = S.msg; $('#vcMsg').className = 'small ' + (S.msg_ok ? 'ok' : 'bad'); }
  if (!on) return;
  // escenas
  $('#vcScenes').innerHTML = (S.scenes || []).map((x) => `<button class="vc-scene ${x.name === S.current ? 'on' : ''}" data-sc="${esc(x.name)}">${esc(x.name)}</button>`).join('');
  $$('#vcScenes [data-sc]').forEach((b) => (b.onclick = () => { vcCmd('vc_scene_switch', b.dataset.sc); VC.sel = null; }));
  const sc = vcScene();
  $('#vcCurName').textContent = sc ? sc.name : '';
  const items = (sc?.items || []);
  if (VC.sel && !items.find((i) => i.id === VC.sel)) VC.sel = null;
  $('#vcItems').innerHTML = items.length ? items.map((i) => `<div class="vc-item ${i.id === VC.sel ? 'on' : ''} ${i.overlay ? 'ov' : ''}" data-id="${i.id}">
      <button class="ic" data-v="${i.id}" title="Mostrar u ocultar">${i.visible ? '👁' : '◌'}</button>
      <span>${esc(i.overlay ? 'Capa de efectos (transparente)' : i.name)}</span>
      <button class="ic" data-l="${i.id}" title="Bloquear">${i.locked ? '🔒' : '🔓'}</button>
      <button class="ic" data-up="${i.id}" title="Subir">▲</button><button class="ic" data-dn="${i.id}" title="Bajar">▼</button></div>`).join('')
    : '<p class="small muted">Escena vacía: añade tu cámara, el juego o cualquier fuente.</p>';
  $$('#vcItems .vc-item').forEach((d) => (d.onclick = (e) => { if (e.target.closest('button')) return; VC.sel = +d.dataset.id; vcRender(); }));
  const it = (id) => items.find((i) => i.id === +id);
  $$('#vcItems [data-v]').forEach((b) => (b.onclick = () => vcCmd('vc_item', sc.name, b.dataset.v, 'visible', it(b.dataset.v).visible ? 0 : 1)));
  $$('#vcItems [data-l]').forEach((b) => (b.onclick = () => vcCmd('vc_item', sc.name, b.dataset.l, 'lock', it(b.dataset.l).locked ? 0 : 1)));
  $$('#vcItems [data-up]').forEach((b) => (b.onclick = () => vcCmd('vc_item', sc.name, b.dataset.up, 'up')));
  $$('#vcItems [data-dn]').forEach((b) => (b.onclick = () => vcCmd('vc_item', sc.name, b.dataset.dn, 'down')));
  const sel = it(VC.sel);
  $('#vcSel').hidden = !sel;
  if (sel) $('#vcSelName').textContent = `Seleccionada: ${sel.overlay ? 'capa de efectos' : sel.name}${sel.locked ? ' (bloqueada)' : ''}`;
  // fuentes para añadir
  const prev = $('#vcExisting').value;
  $('#vcExisting').innerHTML = (S.sources || []).map((x) => `<option value="${esc(x.name)}">${esc(x.name)}</option>`).join('') || '<option value="">(no hay fuentes)</option>';
  if (prev) $('#vcExisting').value = prev;
  // tipos de fuente: los de este OBS (como su botón «+»), los habituales primero
  const types = S.types || [];
  if (types.length && $('#vcKind').dataset.n != types.length) {
    const top = ['dshow_input', 'game_capture', 'monitor_capture', 'window_capture', 'browser_source', 'image_source', 'ffmpeg_source', 'text_gdiplus', 'color_source'];
    const sorted = [...types].sort((a, b) => ((top.indexOf(a.id) + 1 || 99) - (top.indexOf(b.id) + 1 || 99)) || a.name.localeCompare(b.name, 'es'));
    $('#vcKind').innerHTML = sorted.map((t) => `<option value="${esc(t.id)}">${esc(t.name)}</option>`).join('');
    $('#vcKind').dataset.n = types.length;
  }
  // cajas sobre la vista previa
  vcBoxes();
  // salidas
  $('#vcRec').textContent = S.rec ? '■ Detener grabación vertical' : '● Grabar vertical';
  $('#vcRec').classList.toggle('danger', !!S.rec);
  $('#vcRecInfo').textContent = S.rec ? `${fmtT(S.rec_s)} · ${baseName(S.rec_file || '')}` : (S.rec_file ? `Última: ${baseName(S.rec_file)}` : '');
  $('#vcStream').textContent = S.stream ? '■ Detener directo vertical' : '▶ Transmitir vertical';
  $('#vcStream').classList.toggle('danger', !!S.stream);
  $('#vcStreamInfo').textContent = S.stream ? `En directo ${fmtT(S.stream_s)}` : (S.stream_err || '');
  $('#vcKeyInfo').textContent = S.has_key ? 'Clave guardada ✓' : 'Sin clave';
  $('#vcWin').textContent = S.window ? 'Ocultar vista previa flotante' : 'Mostrar vista previa flotante';
  $('#vcEnc').textContent = `Codificador: ${S.encoder || '—'}. La grabación vertical se guarda en la carpeta de grabaciones de OBS, con «vertical» en el nombre.`;
  if (!VC.filled) {
    VC.filled = true;
    $('#vcRecMain').checked = !!S.rec_with_main; $('#vcStreamMain').checked = !!S.str_with_main;
    $('#vcRecKbps').value = S.rec_kbps || 12000; $('#vcStrKbps').value = S.str_kbps || 6000;
    $('#vcServer').value = S.server || ''; $('#vcSize').value = `${S.w}x${S.h}`; $('#vcTrans').value = S.trans_ms ?? 300;
  }
}

function vcBoxes() {
  if (VC.drag) return;
  const S = VC.st, sc = vcScene();
  const stage = $('#vcStage');
  const k = stage.clientWidth / (S.w || 1080);
  $('#vcBoxes').innerHTML = (sc?.items || []).filter((i) => i.visible && !i.overlay).slice().reverse().map((i) =>
    `<div class="vc-box ${i.id === VC.sel ? 'on' : ''} ${i.locked ? 'lk' : ''}" data-id="${i.id}" style="left:${i.x * k}px;top:${i.y * k}px;width:${i.w * k}px;height:${i.h * k}px"><span>${esc(i.name)}</span>${i.id === VC.sel && !i.locked ? '<i class="rz"></i>' : ''}</div>`).join('');
  $$('#vcBoxes .vc-box').forEach((b) => (b.onpointerdown = (e) => vcDragStart(e, b)));
}

function vcDragStart(e, el) {
  const id = +el.dataset.id, sc = vcScene(), item = sc.items.find((i) => i.id === id);
  if (VC.sel !== id) { VC.sel = id; vcRender(); return; }
  if (item.locked) return;
  e.preventDefault();
  const S = VC.st, k = $('#vcStage').clientWidth / S.w, resize = e.target.classList.contains('rz');
  const box = $(`#vcBoxes .vc-box[data-id="${id}"]`);
  VC.drag = { id, scene: sc.name, sx: e.clientX, sy: e.clientY, x: item.x, y: item.y, w: item.w, h: item.h, nx: item.x, ny: item.y, nw: item.w, nh: item.h };
  const snap = 14 / k, gV = $('#vcGuideV'), gH = $('#vcGuideH');
  const move = (ev) => {
    const d = VC.drag, dx = (ev.clientX - d.sx) / k, dy = (ev.clientY - d.sy) / k;
    gV.style.display = gH.style.display = 'none';
    if (resize) {
      d.nw = Math.max(40, d.w + dx);
      d.nh = ev.shiftKey ? Math.max(40, d.h + dy) : d.nw * d.h / d.w; // proporción fija salvo con Mayús
      if (Math.abs(d.x + d.nw - S.w) < snap) d.nw = S.w - d.x;
    } else {
      d.nx = d.x + dx; d.ny = d.y + dy;
      const cx = d.nx + d.w / 2, cy = d.ny + d.h / 2;
      if (Math.abs(d.nx) < snap) d.nx = 0;
      if (Math.abs(d.nx + d.w - S.w) < snap) d.nx = S.w - d.w;
      if (Math.abs(cx - S.w / 2) < snap) { d.nx = S.w / 2 - d.w / 2; gV.style.display = 'block'; }
      if (Math.abs(d.ny) < snap) d.ny = 0;
      if (Math.abs(d.ny + d.h - S.h) < snap) d.ny = S.h - d.h;
      if (Math.abs(cy - S.h / 2) < snap) { d.ny = S.h / 2 - d.h / 2; gH.style.display = 'block'; }
    }
    Object.assign(box.style, { left: d.nx * k + 'px', top: d.ny * k + 'px', width: d.nw * k + 'px', height: d.nh * k + 'px' });
  };
  const up = () => {
    window.removeEventListener('pointermove', move); window.removeEventListener('pointerup', up);
    gV.style.display = gH.style.display = 'none';
    const d = VC.drag; VC.drag = null;
    if (Math.abs(d.nx - d.x) + Math.abs(d.ny - d.y) + Math.abs(d.nw - d.w) + Math.abs(d.nh - d.h) > 1)
      vcCmd('vc_item', d.scene, d.id, 'rect', Math.round(d.nx), Math.round(d.ny), Math.round(d.nw), Math.round(d.nh));
  };
  window.addEventListener('pointermove', move); window.addEventListener('pointerup', up);
}

async function vcTick() {
  if (location.hash !== '#vertical') { VC.timer = null; return; }
  try {
    const st = await api('/api/vcanvas/state');
    VC.miss = st.obs ? 0 : (VC.miss || 0) + 1;
    if (st.obs || VC.miss > 3 || !VC.st) VC.st = st; // un fallo suelto no cambia lo que se ve
    vcRender();
  } catch (e) {}
  // vista previa: el plugin solo la genera mientras se pide
  VC.timer = setTimeout(vcTick, 700);
}
function vcPreviewLoop() {
  if (location.hash !== '#vertical') { VC.pvTimer = null; $('#vcImg').removeAttribute('src'); VC.streaming = false; return; }
  const img = $('#vcImg');
  if (VC.st?.attached && !VC.streaming) {
    VC.streaming = true;
    img.onerror = () => { VC.streaming = false; }; // se reintenta en la siguiente vuelta
    img.src = '/api/vcanvas/stream.mjpg?t=' + Date.now();
  }
  if (!VC.st?.attached && VC.streaming) { VC.streaming = false; img.removeAttribute('src'); }
  VC.pvTimer = setTimeout(vcPreviewLoop, 2000);
}
function vcStart() { if (!VC.timer) vcTick(); if (!VC.pvTimer) vcPreviewLoop(); }

$('#vcEnable').onclick = () => { vcCmd('vc_enable'); toast('Activando el lienzo vertical…'); };
$('#vcDisable').onclick = () => { if (confirm('Se quitará el lienzo vertical de OBS. Sus escenas quedan guardadas y vuelven al activarlo. ¿Desactivar?')) vcCmd('vc_disable'); };
$('#vcAddScene').onclick = () => { vcCmd('vc_scene_add', $('#vcNewScene').value.trim() || 'Vertical'); $('#vcNewScene').value = ''; };
$('#vcRenScene').onclick = () => { const sc = vcScene(), n = $('#vcNewScene').value.trim(); if (!sc || !n) return toast('Escribe el nombre nuevo en el cuadro'); vcCmd('vc_scene_rename', sc.name, n); $('#vcNewScene').value = ''; };
$('#vcDelScene').onclick = () => { const sc = vcScene(); if (sc && confirm(`¿Borrar la escena vertical «${sc.name}»? Las fuentes no se borran.`)) vcCmd('vc_scene_remove', sc.name); };
$('#vcAddExisting').onclick = () => { const sc = vcScene(), n = $('#vcExisting').value; if (sc && n) vcCmd('vc_add', sc.name, n); };
$('#vcAddNew').onclick = () => { const sc = vcScene(); if (sc) { vcCmd('vc_new', sc.name, $('#vcKind').value, $('#vcKindName').value.trim()); $('#vcKindName').value = ''; toast('Configúrala en la ventana de OBS que se abre'); } };
$('#vcOverlay').onclick = () => vcCmd('vc_overlay');
$('#vcImport').onclick = () => { const sc = vcScene(); if (sc) vcCmd('vc_import', sc.name); };
$('#vcWin').onclick = () => vcCmd('vc_window', VC.st?.window ? 0 : 1);
$$('#vcSel [data-lay]').forEach((b) => (b.onclick = () => { const sc = vcScene(); if (sc && VC.sel) vcCmd('vc_item', sc.name, VC.sel, 'layout', b.dataset.lay); }));
$$('#vcSel [data-ia]').forEach((b) => (b.onclick = () => {
  const sc = vcScene(); if (!sc || !VC.sel) return;
  if (b.dataset.ia === 'remove' && !confirm('¿Quitarla de esta escena vertical? La fuente sigue existiendo en OBS.')) return;
  vcCmd('vc_item', sc.name, VC.sel, b.dataset.ia);
}));
$('#vcRec').onclick = () => vcCmd(VC.st?.rec ? 'vc_rec_stop' : 'vc_rec_start');
$('#vcStream').onclick = () => { if (!VC.st?.stream && !VC.st?.has_key) return toast('Guarda primero el servidor y la clave'); vcCmd(VC.st?.stream ? 'vc_stream_stop' : 'vc_stream_start'); };
$('#vcRecMain').onchange = () => vcCmd('vc_set', 'rec_with_main', $('#vcRecMain').checked ? 1 : 0);
$('#vcStreamMain').onchange = () => vcCmd('vc_set', 'str_with_main', $('#vcStreamMain').checked ? 1 : 0);
$('#vcRecKbps').onchange = () => vcCmd('vc_set', 'rec_kbps', $('#vcRecKbps').value);
$('#vcStrKbps').onchange = () => vcCmd('vc_set', 'str_kbps', $('#vcStrKbps').value);
$('#vcServer').onchange = () => vcCmd('vc_set', 'server', $('#vcServer').value.trim());
$('#vcSize').onchange = () => vcCmd('vc_set', 'size', $('#vcSize').value);
$('#vcTrans').onchange = () => vcCmd('vc_set', 'trans_ms', $('#vcTrans').value);
$('#vcKeySave').onclick = async () => {
  try { await api('/api/vcanvas/key', { method: 'POST', body: { key: $('#vcKey').value.trim() } }); $('#vcKey').value = ''; toast('Clave guardada (cifrada)'); } catch (e) { toast(e.message); }
};
window.addEventListener('hashchange', () => { if (location.hash === '#vertical') { VC.filled = false; vcStart(); } });
if (location.hash === '#vertical') vcStart();


// ======================================================================
// Soporte y versión
// ======================================================================
async function abLoad() {
  let st = {};
  try { st = await api('/api/status'); } catch (e) {}
  const o = st.obs || {};
  const lines = [
    `PRO para OBS Studio · panel ${st.version || '?'} · plugin ${o.plugin_version || '(OBS cerrado)'}`,
    `OBS Studio ${o.obs_version || '?'} · ${navigator.userAgent.match(/Windows NT [\d.]+/)?.[0] || navigator.platform}`,
    `Motor: ${st.engine_found ? 'listo' : 'no encontrado'} · búfer: ${o.ring_active ? 'activo' : 'inactivo'} ${o.width ? `${o.width}x${o.height}` : ''} · codificador: ${o.encoder || '?'}`,
    `Fecha: ${new Date().toLocaleString('es')}`,
  ];
  $('#abVer').textContent = `Versión ${st.version || '?'}${o.obs_version ? ` · OBS ${o.obs_version}` : ''}`;
  $('#abReport').textContent = lines.join('\n');
}
$$('[data-ab]').forEach((b) => (b.onclick = () => api('/api/about/open', { method: 'POST', body: { what: b.dataset.ab } }).catch((e) => toast(e.message))));
const abClip = async (t, ok) => { try { await navigator.clipboard.writeText(t); toast(ok); } catch (e) { toast('Selecciona el texto y cópialo con Ctrl+C'); } };
$('#abCopy').onclick = () => abClip($('#abReport').textContent, 'Informe copiado: pégalo en tu mensaje');
$('#abCopyMail').onclick = () => abClip('numero2474@gmail.com', 'Correo de PayPal copiado');
window.addEventListener('hashchange', () => { if (location.hash === '#acerca') abLoad(); });
if (location.hash === '#acerca') abLoad();
