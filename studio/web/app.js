// AI Viral Clips Studio — interfaz del Panel del Creador
const $ = (s) => document.querySelector(s);
const $$ = (s) => [...document.querySelectorAll(s)];
let clips = [], status = {}, accounts = {}, cur = null, curFmt = '9x16', edState = null;

const api = async (path, opts = {}) => {
  const r = await fetch(path, { headers: { 'Content-Type': 'application/json' }, ...opts,
    body: opts.body ? JSON.stringify(opts.body) : undefined });
  const j = await r.json().catch(() => ({}));
  if (!r.ok) throw new Error(j.error || ('HTTP ' + r.status));
  return j;
};
const toast = (m, ms = 3200) => { const t = $('#toast'); t.textContent = m; t.classList.remove('hidden');
  clearTimeout(toast._t); toast._t = setTimeout(() => t.classList.add('hidden'), ms); };
const esc = (s) => String(s ?? '').replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
const fmtDur = (s) => { s = Math.round(s || 0); return Math.floor(s / 60) + ':' + String(s % 60).padStart(2, '0'); };
const LAY = { circle: 'Cámara redonda', split: 'Cámara+vídeo', face: 'Rostro', blur: 'Difuso', center: 'Centro', wide: '16:9' };
const PLAT = {
  youtube: { n: 'YouTube Shorts', ic: '▶', c: '#ff0033', acc: 'youtube' },
  tiktok: { n: 'TikTok', ic: '♪', c: '#111', acc: 'tiktok' },
  instagram: { n: 'Instagram Reels', ic: '◎', c: 'linear-gradient(45deg,#f58529,#dd2a7b,#8134af)', acc: 'meta' },
  facebook: { n: 'Facebook Reels', ic: 'f', c: '#1877f2', acc: 'meta' },
};

// ---------- navegación ----------
function show(view) {
  $$('.view').forEach((v) => v.classList.toggle('on', v.id === 'v-' + view));
  $$('nav a').forEach((a) => a.classList.toggle('on', a.dataset.view === view));
  if (view === 'accounts') loadAccounts();
  if (view === 'settings') loadSettings();
}
window.addEventListener('hashchange', () => show(location.hash.slice(1) || 'clips'));

// ---------- biblioteca ----------
async function refresh() {
  try {
    [clips, status] = await Promise.all([api('/api/clips'), api('/api/status')]);
  } catch (e) { $('#engineState').textContent = 'Sin conexión con el panel'; return; }
  $('#engineState').innerHTML = (status.engine_found ? '🟢 Motor listo' : '🔴 Motor no encontrado') +
    `<br><span class="small">v${esc(status.version)}</span>`;
  renderJobs(); renderGrid();
  if (cur) { const n = clips.find((c) => c.id === cur.id); if (n) updateEditorLive(n); }
}

function renderJobs() {
  const active = (status.jobs || []).filter((j) => !['listo', 'publicado', 'error'].includes(j.status));
  $('#jobsBar').innerHTML = active.map((j) => `<div class="job"><b>${j.kind === 'publish' ? '🚀' : j.kind === 'import' ? '📥' : '✨'}</b>
    <span>${esc(j.label)}</span><span class="muted">${esc(j.status)} ${esc(j.detail || '')}</span>
    <div class="bar"><i style="width:${Math.max(5, (j.progress || 0) * 100)}%"></i></div></div>`).join('');
  $('#activity').innerHTML = (status.jobs || []).map((j) => `<div class="job"><b>${esc(j.started.slice(11))}</b><span>${esc(j.label)}</span>
    <span class="${j.status === 'error' ? 'muted' : ''}" style="color:${j.status === 'error' ? 'var(--bad)' : j.status === 'publicado' || j.status === 'listo' ? 'var(--ok)' : 'var(--warn)'}">${esc(j.status)}</span>
    <span class="muted small">${esc(j.detail || '')}</span></div>`).join('') || '<p class="muted">Sin actividad todavía.</p>';
}

function pubDots(c) {
  const p = c.publish || {};
  return Object.keys(PLAT).map((k) => {
    const s = p[k]?.status; const cls = s === 'publicado' ? 'ok' : s === 'subiendo' ? 'up' : s === 'error' ? 'err' : '';
    return `<span class="dot ${cls}" title="${PLAT[k].n}: ${s || 'sin publicar'}">${PLAT[k].ic}</span>`;
  }).join('');
}

function renderGrid() {
  const q = $('#search').value.toLowerCase(), f = $('#filter').value;
  const list = clips.filter((c) => {
    if (q && !((c.title || '') + ' ' + (c.transcript || '')).toLowerCase().includes(q)) return false;
    const pub = Object.values(c.publish || {}).some((x) => x.status === 'publicado');
    if (f === 'listo' && c.status !== 'listo') return false;
    if (f === 'procesando' && c.status !== 'procesando') return false;
    if (f === 'pub' && !pub) return false;
    if (f === 'nopub' && pub) return false;
    if (f.startsWith('t:') && c.type !== f.slice(2)) return false;
    return true;
  });
  $('#clipCount').textContent = `${clips.length} clips · la puntuación es una estimación explicable, no una promesa de visualizaciones`;
  $('#empty').classList.toggle('hidden', clips.length > 0);
  const html = list.map((c) => {
    const out = (c.outputs || [])[0];
    const lay = (c.layouts || {})['9x16'];
    const st = c.status === 'procesando' ? '<span class="badge b-state proc">⏳ Procesando</span>' :
      c.status === 'error' ? '<span class="badge b-state err">⚠ Error</span>' : '';
    return `<div class="clip" data-id="${esc(c.id)}">
      <div class="thumb"><img loading="lazy" src="/media/${encodeURIComponent(c.folder)}/thumb.jpg?v=${c.thumb_v}" onerror="this.style.display='none'">
        ${out ? `<video muted loop playsinline preload="none" data-src="/media/${encodeURIComponent(c.folder)}/${encodeURIComponent(out)}"></video>` : ''}
        <span class="badge b-score">★ ${Math.round(c.score || 0)}</span>${st}
        ${c.type_label && !st ? `<span class="badge b-state">${esc(c.type_label)}</span>` : ''}
        ${lay ? `<span class="badge b-lay">${LAY[lay] || lay}</span>` : ''}
        <span class="badge b-dur">${fmtDur(c.duration_final)}</span></div>
      <div class="info"><div class="t">${esc(c.title || 'Clip')}</div>
        <div class="m"><span>${esc((c.created || '').slice(5, 16))}</span><span class="dots">${pubDots(c)}</span></div></div></div>`;
  }).join('');
  const g = $('#grid');
  if (g._last !== html) { g.innerHTML = html; g._last = html; bindCards(); }
}

function bindCards() {
  $$('.clip').forEach((el) => {
    const v = el.querySelector('video');
    el.onmouseenter = () => { if (v) { if (!v.src) v.src = v.dataset.src; v.play().catch(() => {}); } };
    el.onmouseleave = () => { if (v) { v.pause(); } };
    el.onclick = () => openEditor(el.dataset.id);
  });
}

async function importVideo() {
  toast('Elige el vídeo en la ventana que se abre…');
  try {
    const r = await api('/api/import', { method: 'POST', body: {} });
    if (r.cancelled) return toast('Importación cancelada');
    toast(`Analizando ${r.file}: la IA buscará los mejores momentos`, 5000);
    refresh();
  } catch (e) { toast('Error: ' + e.message); }
}
window.importVideo = importVideo;

// ---------- editor ----------
function setSeg(id, v) { $$(`#${id} button`).forEach((b) => b.classList.toggle('on', b.dataset.v === v)); }
function getSeg(id) { return $(`#${id} button.on`)?.dataset.v; }
$$('.seg').forEach((s) => s.addEventListener('click', (e) => { if (e.target.dataset.v) setSeg(s.id, e.target.dataset.v); }));

function openEditor(id) {
  const c = clips.find((x) => x.id === id); if (!c) return;
  cur = c; curFmt = (c.outputs || [])[0]?.match(/clip_(.+)\.mp4/)?.[1] || '9x16';
  const ed = c.edit || {};
  edState = JSON.parse(JSON.stringify(ed));
  $('#editor').classList.remove('hidden');
  $('#edTitle').textContent = c.title || 'Clip';
  $('#edSub').textContent = ` · ${c.created || ''} · ${c.category || ''} · origen: ${c.trigger || ''}`;
  setSeg('layoutSeg', ed.layout || 'auto'); setSeg('capSeg', ({amarillo:'viral',verde:'hormozi'})[ed.caption_style] || ed.caption_style || 'viral');
  const map = { fxVoice: 'voice_enhance', fxHD: 'enhance_video', fxIntro: 'intro_punch', fxZoom: 'zoom', fxShake: 'shake', fxTrans: 'transitions', fxSfx: 'sfx', fxHook: 'hook', fxCaps: 'captions', fxTrim: 'trim_silence', fxLoud: 'loudnorm' };
  for (const [el, k] of Object.entries(map)) $('#' + el).checked = ed[k] !== false;
  $('#fxBar').checked = !!ed.progress_bar;
  setSeg('trSeg', ed.transition_style || 'dinamico');
  $$('.fmtc').forEach((x) => (x.checked = (c.formats || ['9x16']).includes(x.value)));
  $('#faceInfo').textContent = c.face?.layout ? `IA: ${c.face.reason || ''} → ${LAY[c.face.layout] || c.face.layout} (${Math.round((c.face.found_ratio || 0) * 100)} % de fotogramas con rostro)` : '';
  $('#txTitle').value = c.title || ''; $('#txHook').value = ed.hook_text || ''; $('#txDesc').value = c.description || '';
  $('#txTags').value = c.hashtags || ''; $('#txTranscript').textContent = c.transcript || '(sin voz transcrita)';
  // corte
  const mo = c.moment || {}; $('#cutStart').value = (+mo.start || 0).toFixed(1); $('#cutEnd').value = (+mo.end || 0).toFixed(1);
  $('#srcVideo').src = '/source/' + encodeURIComponent(c.id);
  drawTimeline();
  $('#edScore').innerHTML = `<span class="sc">★ ${Math.round(c.score || 0)}/100</span> <span class="muted">${esc(c.score_note || '')}</span>
    <ul>${(c.reasons || []).map((r) => `<li>${esc(r.explicacion)} <span class="muted">(${esc(r.factor)} ${r.valor})</span></li>`).join('')}</ul>`;
  renderFmtTabs(); loadVideo(); renderPublish();
  loadAccounts(true);
}

function renderFmtTabs() {
  const outs = (cur.outputs || []).map((o) => o.match(/clip_(.+)\.mp4/)?.[1]).filter(Boolean);
  $('#fmtTabs').innerHTML = outs.map((f) => `<button class="${f === curFmt ? 'on' : ''}" data-f="${f}">${f.replace('x', ':')}</button>`).join('');
  $$('#fmtTabs button').forEach((b) => (b.onclick = () => { curFmt = b.dataset.f; renderFmtTabs(); loadVideo(); }));
}

function loadVideo() {
  const v = $('#edVideo'), file = `clip_${curFmt}.mp4`;
  const ph = $('.phone'); ph.classList.toggle('sq', curFmt === '1x1'); ph.classList.toggle('wide', curFmt === '16x9');
  const url = `/media/${encodeURIComponent(cur.folder)}/${file}?v=${encodeURIComponent(cur.updated || cur.created || '')}`;
  if (v.dataset.url !== url) { v.src = url; v.dataset.url = url; }
  $('#edDownload').href = url; $('#edDownload').setAttribute('download', `${cur.folder}_${curFmt}.mp4`);
  $('#edBusy').classList.toggle('hidden', cur.status !== 'procesando');
}

function updateEditorLive(n) {
  const was = cur.status; cur = n;
  if (was === 'procesando' && n.status !== 'procesando') {
    $('#edVideo').dataset.url = ''; renderFmtTabs(); loadVideo();
    toast(n.status === 'listo' ? '✨ Clip producido de nuevo' : '⚠ La producción falló (ver engine.log)');
    $('#faceInfo').textContent = n.face?.layout ? `IA: ${n.face.reason || ''} → ${LAY[n.face.layout] || n.face.layout}` : '';
    drawTimeline();
  }
  $('#edBusy').classList.toggle('hidden', n.status !== 'procesando');
  renderPublishStatus();
}

function drawTimeline() {
  const d = cur.source_duration || cur.moment?.end || 1;
  const a = +$('#cutStart').value, b = +$('#cutEnd').value;
  $('#cutLen').value = fmtDur(b - a);
  const tl = $('#timeline');
  tl.querySelectorAll('.tl-seg').forEach((x) => x.remove());
  $('#tlWin').style.left = (a / d * 100) + '%'; $('#tlWin').style.width = ((b - a) / d * 100) + '%';
  for (const s of (cur.segments || [])) {
    const el = document.createElement('div'); el.className = 'tl-seg';
    el.style.left = (s[0] / d * 100) + '%'; el.style.width = ((s[1] - s[0]) / d * 100) + '%'; tl.appendChild(el);
  }
}
$('#srcVideo').addEventListener('timeupdate', () => {
  const d = cur?.source_duration || 1; $('#tlHead').style.left = ($('#srcVideo').currentTime / d * 100) + '%';
});
$('#timeline').addEventListener('click', (e) => {
  const r = e.currentTarget.getBoundingClientRect(); const d = cur.source_duration || 1;
  $('#srcVideo').currentTime = (e.clientX - r.left) / r.width * d;
});
['cutStart', 'cutEnd'].forEach((id) => $('#' + id).addEventListener('input', drawTimeline));
$('#markIn').onclick = () => { $('#cutStart').value = $('#srcVideo').currentTime.toFixed(1); drawTimeline(); };
$('#markOut').onclick = () => { $('#cutEnd').value = $('#srcVideo').currentTime.toFixed(1); drawTimeline(); };
$('#cutReset').onclick = () => { const mo = cur.moment || {}; $('#cutStart').value = (+mo.start).toFixed(1); $('#cutEnd').value = (+mo.end).toFixed(1); drawTimeline(); };

$$('.tabs button').forEach((b) => (b.onclick = () => {
  $$('.tabs button').forEach((x) => x.classList.toggle('on', x === b));
  $$('.tab').forEach((t) => t.classList.toggle('on', t.id === 't-' + b.dataset.tab));
  $('.apply').classList.toggle('hidden', b.dataset.tab === 'publish');
}));

$('#edClose').onclick = () => { $('#editor').classList.add('hidden'); $('#edVideo').pause(); $('#srcVideo').pause(); cur = null; };
$('#edOpen').onclick = () => api(`/api/clips/${cur.id}/open`, { method: 'POST' });
$('#edDelete').onclick = async () => {
  if (!confirm('¿Mover este clip a la papelera de AI Viral Clips? (carpeta clips/_papelera)')) return;
  await api(`/api/clips/${cur.id}/delete`, { method: 'POST' }); $('#edClose').onclick(); refresh(); toast('Clip movido a la papelera');
};
$('#edApply').onclick = async () => {
  const formats = $$('.fmtc').filter((x) => x.checked).map((x) => x.value);
  if (!formats.length) return toast('Elige al menos un formato');
  const a = +$('#cutStart').value, b = +$('#cutEnd').value;
  if (!(b - a >= 3)) return toast('El corte debe durar al menos 3 segundos');
  const edit = {
    layout: getSeg('layoutSeg'), caption_style: getSeg('capSeg'),
    zoom: $('#fxZoom').checked, shake: $('#fxShake').checked, transitions: $('#fxTrans').checked, sfx: $('#fxSfx').checked,
    hook: $('#fxHook').checked, captions: $('#fxCaps').checked, trim_silence: $('#fxTrim').checked, loudnorm: $('#fxLoud').checked,
    start: a, end: b, hook_text: $('#txHook').value.trim(), transition_style: getSeg('trSeg'),
    progress_bar: $('#fxBar').checked, voice_enhance: $('#fxVoice').checked, enhance_video: $('#fxHD').checked, intro_punch: $('#fxIntro').checked,
  };
  try {
    await api(`/api/clips/${cur.id}/edit`, { method: 'POST', body: { edit, formats, title: $('#txTitle').value,
      description: $('#txDesc').value, hashtags: $('#txTags').value } });
    cur.status = 'procesando'; $('#edBusy').classList.remove('hidden'); toast('Produciendo con tus ajustes…'); refresh();
  } catch (e) { toast('Error: ' + e.message); }
};
$('#txSave').onclick = async () => {
  await api(`/api/clips/${cur.id}/meta`, { method: 'POST', body: { title: $('#txTitle').value, description: $('#txDesc').value, hashtags: $('#txTags').value } });
  toast('Texto guardado'); refresh();
};
$('#txCopy').onclick = () => { navigator.clipboard.writeText($('#txTitle').value + '\n\n' + $('#txDesc').value); toast('Copiado'); };

// ---------- publicar ----------
function renderPublish() {
  $('#pubTargets').innerHTML = Object.entries(PLAT).map(([k, p]) => {
    const a = accounts[p.acc] || {}; const ok = a.connected && (k !== 'instagram' || (a.pages || []).some((x) => x.id === a.selected_page && x.ig));
    const sub = !a.connected ? 'No conectada' : k === 'instagram' && !ok ? 'Sin Instagram profesional vinculado' :
      (k === 'facebook' || k === 'instagram') ? ((a.pages || []).find((x) => x.id === a.selected_page)?.[k === 'instagram' ? 'ig' : 'name'] || a.account) : a.account;
    return `<label class="pt ${ok ? '' : 'off'}"><input type="checkbox" value="${k}" ${ok ? '' : 'disabled'}>
      <span class="dot" style="background:${p.c};color:#fff">${p.ic}</span><div><b>${p.n}</b><small>${esc(sub || '')}</small></div></label>`;
  }).join('');
  renderPublishStatus();
}
function renderPublishStatus() {
  if (!cur) return; const p = cur.publish || {};
  $('#pubStatus').innerHTML = Object.entries(p).map(([k, s]) => `<div class="ps"><b>${PLAT[k]?.n || k}</b> — ${esc(s.status)}
    ${s.status === 'subiendo' ? Math.round((s.progress || 0) * 100) + ' %' : ''}
    ${s.url ? `· <a href="${esc(s.url)}" target="_blank">abrir</a>` : ''} ${s.note ? `<div class="muted small">${esc(s.note)}</div>` : ''}
    ${s.error ? `<div class="small" style="color:var(--bad)">${esc(s.error)}</div>` : ''}</div>`).join('');
}
$('#pubGo').onclick = async () => {
  const platforms = $$('#pubTargets input:checked').map((x) => x.value);
  if (!platforms.length) return toast('Marca al menos una red conectada (pestaña Cuentas)');
  try {
    const r = await api(`/api/clips/${cur.id}/publish`, { method: 'POST', body: { platforms, privacy: $('#pubPrivacy').value,
      title: $('#txTitle').value, description: $('#txDesc').value } });
    toast(r.started.length ? '🚀 Subiendo a ' + r.started.join(', ') : 'No se inició ninguna subida');
    if (r.errors?.length) setTimeout(() => toast(r.errors.join(' · '), 5000), 1500);
    refresh();
  } catch (e) { toast('Error: ' + e.message); }
};

// ---------- cuentas ----------
async function loadAccounts(silent) {
  try { accounts = await api('/api/accounts'); } catch (e) { return; }
  if (cur) renderPublish();
  if (silent) return;
  const card = (key, name, ic, color, extra = '') => {
    const a = accounts[key] || {};
    const st = a.connected ? `<span class="st ok">● Conectada${a.account ? ' como ' + esc(a.account) : ''}</span>` :
      a.configured ? '<span class="st muted">○ Sin conectar</span>' : '<span class="st" style="color:var(--warn)">⚠ Falta la app de desarrollador (Ajustes)</span>';
    const btn = a.connected ? `<button class="btn" onclick="disconnect('${key}')">Desconectar</button>` :
      `<a class="btn primary" ${a.configured ? `href="/oauth/${key}/start" target="_blank"` : 'href="#settings"'}>Conectar</a>`;
    return `<div class="acc"><div class="h"><div class="ic" style="background:${color}">${ic}</div><div><b>${name}</b><br>${st}</div></div>${extra}${btn}</div>`;
  };
  const m = accounts.meta || {};
  const pages = (m.pages || []).length ? `<label>Página de Facebook (y su Instagram)<select onchange="selPage(this.value)">${m.pages.map((p) =>
    `<option value="${esc(p.id)}" ${p.id === m.selected_page ? 'selected' : ''}>${esc(p.name)}${p.ig ? ' · IG @' + esc(p.ig) : ''}</option>`).join('')}</select></label>` : '';
  $('#accounts').innerHTML =
    card('youtube', 'YouTube Shorts', '▶', '#ff0033', '<p class="muted small">Sube como Short (vertical, hasta 3 min).</p>') +
    card('tiktok', 'TikTok', '♪', '#111', '<p class="muted small">Publicación directa con la API oficial de TikTok.</p>') +
    card('meta', 'Facebook + Instagram', 'f', 'linear-gradient(45deg,#1877f2,#dd2a7b)', '<p class="muted small">Reels en tu página y en tu cuenta profesional de Instagram vinculada.</p>' + pages);
}
window.disconnect = async (k) => { await api(`/api/accounts/${k}/disconnect`, { method: 'POST' }); loadAccounts(); };
window.selPage = async (id) => { await api('/api/accounts/meta/page', { method: 'POST', body: { page: id } }); loadAccounts(); };
window.addEventListener('focus', () => loadAccounts(!$('#v-accounts').classList.contains('on')));

// ---------- ajustes ----------
async function loadSettings() {
  const s = await api('/api/settings'), a = s.app || {};
  $('#defCat').value = s.defaults?.category || 'gaming'; $('#defLang').value = s.defaults?.lang || 'auto'; $('#defFmt').value = s.defaults?.formats || '9x16';
  $('#ytId').value = a.youtube?.client_id || ''; $('#ytSecret').value = a.youtube?.client_secret || '';
  $('#ttKey').value = a.tiktok?.client_key || ''; $('#ttSecret').value = a.tiktok?.client_secret || '';
  $('#fbId').value = a.meta?.app_id || ''; $('#fbSecret').value = a.meta?.app_secret || ''; $('#fbVer').value = a.meta?.graph_version || '';
  const acc = await api('/api/accounts');
  $('#ytRedir').textContent = 'URI de redirección: ' + acc.youtube.redirect;
  $('#ttRedir').textContent = 'URI de redirección (Desktop): ' + acc.tiktok.redirect;
  $('#fbRedir').textContent = 'URI de redirección OAuth válida: ' + acc.meta.redirect;
  $('#info').textContent = `Panel ${status.version}\nCarpeta de clips: ${status.clips_root}\nMotor: ${status.engine}\nApps incluidas en el producto: ${s.builtin_apps ? 'sí' : 'no'}`;
}
$('#saveDefaults').onclick = async () => {
  await api('/api/settings', { method: 'POST', body: { defaults: { category: $('#defCat').value, lang: $('#defLang').value, formats: $('#defFmt').value } } });
  toast('Guardado');
};
$('#saveApps').onclick = async () => {
  await api('/api/settings', { method: 'POST', body: { app: {
    youtube: { client_id: $('#ytId').value.trim(), client_secret: $('#ytSecret').value.trim() },
    tiktok: { client_key: $('#ttKey').value.trim(), client_secret: $('#ttSecret').value.trim() },
    meta: { app_id: $('#fbId').value.trim(), app_secret: $('#fbSecret').value.trim(), graph_version: $('#fbVer').value.trim() } } } });
  toast('Credenciales guardadas en este equipo');
};

// ---------- inicio ----------
$('#btnImport').onclick = importVideo;
$('#btnFolder').onclick = () => api('/api/open-library', { method: 'POST' });
$('#search').oninput = renderGrid; $('#filter').onchange = renderGrid;
show(location.hash.slice(1) || 'clips');
refresh(); setInterval(refresh, 3000);
