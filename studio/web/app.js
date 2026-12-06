// AI Viral Clips — Panel del Creador
const $ = (s) => document.querySelector(s);
const $$ = (s) => [...document.querySelectorAll(s)];
let clips = [], status = {}, accounts = {}, storage = null, cur = null, curFmt = '9x16', fails = 0;
// abierto como panel acoplado de OBS (el cargador añade ?dock=1)
const DOCK = new URLSearchParams(location.search).has('dock');
document.body.classList.toggle('dock', DOCK);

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
  renderJobs(active); renderGrid(); renderHome(); renderPubs();
  if (cur) { const n = clips.find((c) => c.id === cur.id); if (n) updateEditorLive(n); }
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
  let ic = 'off', t = 'OBS no está abierto', sub = 'Abre OBS con AI Viral Clips para capturar clips del directo.';
  if (o.online && o.detecting) { ic = ''; t = 'Momento detectado'; sub = 'Guardando el clip con unos segundos de reacción…'; }
  else if (o.online && o.ring_active) { ic = ''; t = 'Todo listo para crear clips';
    sub = o.continuous ? 'La IA está analizando tu transmisión de forma continua' : o.auto_detect ? 'Detección por audio activa' : 'Pulsa «Crear clip ahora» para guardar el momento'; }
  else if (o.online) { ic = 'warn'; t = 'El búfer de captura está detenido'; sub = 'Actívalo en Herramientas > AI Viral Clips.'; }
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
  return `<div class="clip" data-id="${esc(c.id)}">
    <div class="thumb"><img loading="lazy" src="/media/${encodeURIComponent(c.folder)}/thumb.jpg?v=${c.thumb_v}" onerror="this.style.display='none'">
      ${path && !miss ? `<video muted loop playsinline preload="none" data-src="/file/${encodeURIComponent(c.id)}/${fmt}?v=${encodeURIComponent(c.updated || '')}"></video>` : ''}
      <span class="badge b-score">★ ${Math.round(c.score || 0)}</span>${st}
      ${c.type_label ? `<span class="badge b-type">${esc(c.type_label)}</span>` : lay ? `<span class="badge b-type">${LAY[lay] || lay}</span>` : ''}
      <span class="badge b-dur">${fmtDur(c.duration_final)}</span></div>
    <div class="info"><div class="t">${esc(c.title || 'Clip')}</div>
      <div class="f ${miss ? 'miss' : ''}" title="${esc(path || '')}">${miss ? 'Vídeo no encontrado' : esc(baseName(path))}</div>
      <div class="m"><span>${esc((c.created || '').slice(5, 16))}</span><span class="dots">${pubDots(c)}</span></div></div></div>`;
}
function renderGrid() {
  const q = $('#search').value.toLowerCase(), f = $('#filter').value;
  const list = clips.filter((c) => {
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
  $('#clipCount').textContent = `${clips.length} clips · la puntuación es una estimación, no una promesa de visualizaciones`;
  $('#empty').classList.toggle('hidden', clips.length > 0);
  const html = list.map(card).join('');
  const g = $('#grid'); if (g._last !== html) { g.innerHTML = html; g._last = html; bindCards('#grid'); }
}
function bindCards(sel) {
  $$(sel + ' .clip').forEach((el) => {
    const v = el.querySelector('video');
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
  $('.apply').classList.toggle('hidden', b.dataset.tab === 'publish' || b.dataset.tab === 'text');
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
  if (!confirm('¿Mover este clip y su vídeo a la papelera de AI Viral Clips?')) return;
  const r = await api(`/api/clips/${cur.id}/delete`, { method: 'POST' }); $('#edClose').onclick(); refresh(); toast('Movido a la papelera: ' + (r.trash || ''));
};
$('#edApply').onclick = async () => {
  const formats = $$('.fmtc').filter((x) => x.checked).map((x) => x.value);
  if (!formats.length) return toast('Elige al menos un formato');
  const a = +$('#cutStart').value, b = +$('#cutEnd').value;
  if (!(b - a >= 3)) return toast('El corte debe durar al menos 3 segundos');
  const edit = { layout: getSeg('layoutSeg'), caption_style: getSeg('capSeg'), transition_style: getSeg('trSeg'), progress_bar: $('#fxBar').checked, start: a, end: b, hook_text: $('#txHook').value.trim() };
  for (const [el, k] of Object.entries(fxMap)) edit[k] = $('#' + el).checked;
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
    const r = await api(`/api/clips/${cur.id}/publish`, { method: 'POST', body: { platforms, privacy: $('#pubPrivacy').value } });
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
    storeRow('Originales (búfer)', s.raw, null, 'Dentro de la carpeta principal') + storeRow('Proyectos', s.projects, null, 'Miniaturas, subtítulos y registros');
  const st = await api('/api/settings'), a = st.app || {};
  $('#defCat').value = st.defaults?.category || 'gaming'; $('#defLang').value = st.defaults?.lang || 'auto'; $('#defFmt').value = st.defaults?.formats || '9x16';
  $('#ytId').value = a.youtube?.client_id || ''; $('#ytSecret').value = a.youtube?.client_secret || '';
  $('#ttKey').value = a.tiktok?.client_key || ''; $('#ttSecret').value = a.tiktok?.client_secret || '';
  $('#fbId').value = a.meta?.app_id || ''; $('#fbSecret').value = a.meta?.app_secret || ''; $('#fbVer').value = a.meta?.graph_version || '';
  const acc = await api('/api/accounts');
  $('#ytRedir').textContent = 'URI de redirección: ' + acc.youtube.redirect; $('#ttRedir').textContent = 'URI de redirección (Desktop): ' + acc.tiktok.redirect; $('#fbRedir').textContent = 'URI de redirección OAuth: ' + acc.meta.redirect;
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
