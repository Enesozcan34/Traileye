// TrailEye page: event list, live stream (SSE), event card and in-browser species/size analysis.
import {analyse, chipText, dateLong, dateShort, num, pct, meters, inRange, DASH} from './hesap.js';

// Loaded only when an analysis is needed, so the page itself works without internet.
const TFJS = 'https://cdn.jsdelivr.net/npm/@tensorflow/tfjs@4.22.0/dist/tf.min.js';
const MOBILENET = 'https://cdn.jsdelivr.net/npm/@tensorflow-models/mobilenet@2.1.1/dist/mobilenet.min.js';
const COCO_SSD = 'https://cdn.jsdelivr.net/npm/@tensorflow-models/coco-ssd@2.2.3/dist/coco-ssd.min.js';
const STALL_S = 30; // analyse with the photos we have if the rest have not arrived by then

const events = new Map(); // id -> event as GET /api/events/{id} returns it
const status = new Map(); // id -> analysis progress text
const started = new Set(); // ids this tab is analysing (guards against a second run)
let queue = Promise.resolve(); // one analysis at a time: the models are heavy
const selected = new Set(); // ids ticked in selection mode
let openId = null, photoIdx = 0, placeBox = null, toastTimer, selecting = false;

const $ = s => document.querySelector(s);
const card = $('#card'), from = $('#from'), to = $('#to');
const esc = v => String(v ?? DASH).replace(/[&<>"']/g, c => `&#${c.charCodeAt(0)};`);
const photoNo = url => Number(url.match(/(\d)\.jpg$/)[1]);
const badge = e => e.night ? `<span class="badge">${e.flash ? 'Night · Flash' : 'Night'}</span>` : '';
const pending = e => status.get(e.id) ?? (e.photos.length ? 'Waiting for species analysis…' : 'Waiting for photos…');

// ---------- camera tilt: the camera sits ~3° clockwise in its box, so photos are turned back by -3° ----------
// The photo is enlarged just enough that no empty corner shows (4:3 frame: cos θ + 4/3·sin θ).
const TILT_DEFAULT = -3;
let tilt = TILT_DEFAULT;
try { const v = parseFloat(localStorage.getItem('traileye-tilt')); if (Number.isFinite(v)) tilt = v; } catch {}
function applyTilt() {
  const r = Math.abs(tilt) * Math.PI / 180;
  document.documentElement.style.setProperty('--tilt', `${tilt}deg`);
  document.documentElement.style.setProperty('--tilt-scale', (Math.cos(r) + 4 / 3 * Math.sin(r)).toFixed(4));
}
applyTilt();

// ---------- data ----------
async function loadAll() {
  const r = await fetch('/api/events');
  if (!r.ok) return;
  events.clear();
  for (const e of (await r.json()).events) events.set(e.id, e);
  render();
}

async function refresh(id) {
  const r = await fetch(`/api/events/${encodeURIComponent(id)}`);
  if (!r.ok) return;
  if (!events.has(id)) toast('New motion detected');
  events.set(id, await r.json());
  render();
}

function connect() {
  const es = new EventSource('/api/stream');
  es.onopen = () => { setConn(true); loadAll(); }; // after a reconnect too: picks up what was missed
  es.onmessage = m => {
    const d = JSON.parse(m.data);
    if (d.type === 'event') refresh(d.id);
    if (d.type === 'deleted') { drop(d.id); render(); }
  };
  es.onerror = () => {
    setConn(false);
    if (es.readyState === EventSource.CLOSED) { es.close(); setTimeout(connect, 3000); } // the browser gave up; start over
  };
}

// ---------- list ----------
function render() {
  const all = [...events.values()].sort((a, b) => b.time - a.time || b.received_at - a.received_at);
  all.forEach(maybeAnalyse); // before drawing, so the queued status shows
  const list = all.filter(e => inRange(e.time, from.value, to.value));
  const shown = new Set(list.map(e => e.id));
  for (const id of selected) if (!shown.has(id)) selected.delete(id); // only rows on screen can be deleted
  $('#empty').hidden = events.size > 0;
  $('#count').textContent = `${list.length} ${list.length === 1 ? 'event' : 'events'}`;
  // selection mode: the row is a <label> around a real checkbox, so a tap or Space toggles it instead of opening the card
  const tag = selecting ? 'label' : 'button';
  // shortcut: thumbnails are the full JPEGs, fine for a demo-sized list; add server-side thumbs past ~100 events
  $('#list').innerHTML = list.map(e => `<li><${tag} class="item" data-id="${esc(e.id)}">
    ${selecting ? `<input type="checkbox" class="pick" value="${esc(e.id)}"${selected.has(e.id) ? ' checked' : ''}>` : ''}
    ${e.photos.length ? `<img src="${esc(e.photos[0])}" alt="" loading="lazy">` : '<span class="nophoto">Waiting for photo</span>'}
    <span class="info"><b>${esc(dateShort(e.time))}${e.time_approx ? ' ≈' : ''}</b>
      <span>${esc(e.analysis ? chipText(e.analysis) : pending(e))}</span></span>
    ${badge(e)}</${tag}></li>`).join('');
  renderBar();
  if (openId) renderCard();
}

function renderBar() {
  const n = selected.size, all = n > 0 && n === $('#list').querySelectorAll('.pick').length;
  $('#edit').hidden = selecting;
  $('#selbar').hidden = !selecting;
  $('#selcount').textContent = `${n} selected`;
  $('#del').disabled = !n;
  $('#selall').textContent = all ? 'Deselect all' : 'Select all';
}

// gone from the server (this tab's Sil or another tab's, via SSE)
function drop(id) {
  events.delete(id);
  status.delete(id);
  selected.delete(id);
  if (openId === id) card.close();
}

function setSelecting(on) {
  selecting = on;
  selected.clear();
  render();
}

from.addEventListener('input', render);
to.addEventListener('input', render);
$('#alldays').addEventListener('click', () => { from.value = to.value = ''; render(); });
$('#edit').addEventListener('click', () => setSelecting(true));
$('#cancel').addEventListener('click', () => setSelecting(false));
$('#selall').addEventListener('click', () => {
  const picks = [...$('#list').querySelectorAll('.pick')], all = selected.size === picks.length;
  for (const c of picks) all ? selected.delete(c.value) : selected.add(c.value);
  render();
});
$('#list').addEventListener('change', ev => {
  ev.target.checked ? selected.add(ev.target.value) : selected.delete(ev.target.value);
  renderBar();
});
$('#del').addEventListener('click', async () => {
  const ids = [...selected];
  setSelecting(false);
  const ok = await Promise.all(ids.map(id => fetch(`/api/events/${encodeURIComponent(id)}`, {method: 'DELETE'})
    .then(r => r.ok || r.status === 404, () => false))); // 404: another tab was first
  ids.forEach((id, i) => ok[i] && drop(id));
  render();
  const failed = ok.filter(x => !x).length;
  toast(failed ? `${failed} could not be deleted` : `${ids.length} deleted`);
});

$('#list').addEventListener('click', ev => {
  const b = ev.target.closest('button.item');
  if (!b) return;
  openId = b.dataset.id;
  const e = events.get(openId), a = e.analysis;
  photoIdx = a?.photo ? Math.max(0, e.photos.findIndex(u => photoNo(u) === a.photo)) : 0; // open on the measured photo
  card.showModal(); // first: the box is scaled from the image's drawn size, which is 0 while the dialog is hidden
  renderCard();
});

// ---------- event card ----------
function renderCard() {
  const e = events.get(openId);
  if (!e) return;
  const a = e.analysis, n = e.photos.length;
  photoIdx = Math.min(photoIdx, Math.max(0, n - 1));
  const url = e.photos[photoIdx];
  const box = url && a?.bbox && a.photo === photoNo(url) ? a.bbox : null;
  const cell = (v, label) => `<div>${esc(v)}<small>${label}</small></div>`;
  card.innerHTML = `
    <div class="viewer">
      ${url ? `<img src="${esc(url)}" alt="Photo ${photoIdx + 1}/${n}" draggable="false">` : '<div class="nophoto">Waiting for photos…</div>'}
      ${box ? '<div class="bbox"></div>' : ''}
      ${n ? `<span class="count">${photoIdx + 1}/${n}</span>` : ''}
      ${n > 1 ? '<button class="nav prev" aria-label="Previous photo">‹</button><button class="nav next" aria-label="Next photo">›</button>' : ''}
      ${a ? `<span class="chip">${esc(chipText(a))}</span>` : ''}
      <button class="close" aria-label="Close">✕</button>
    </div>
    ${url ? `<div class="tilt"><label for="tilt">Tilt correction</label><input id="tilt" type="range" min="-10" max="10" step="0.5" value="${tilt}"><output>${tilt.toLocaleString('en-GB')}°</output></div>` : ''}
    <section class="sec">
      <div class="row"><b>${esc(dateLong(e.time))}</b>${badge(e)}</div>
      <div class="sub">${esc(e.device)} · Event ${esc(String(e.seq).padStart(6, '0'))}${e.time_approx ? ' · ≈ approximate time' : ''}</div>
    </section>
    <section class="sec"><div class="box">${a ? species(e, a) : `<span class="muted">${esc(pending(e))}</span>`}</div></section>
    <section class="sec"><div class="strip">
      ${cell(num(e.temp_c, 1, '°C'), 'Temperature')}${cell(num(e.pressure_hpa, 0, 'hPa'), 'Pressure')}${cell(num(e.lux, 0, 'lx'), 'Light')}
      ${cell(meters(e.distance_mm), 'Distance')}${cell(num(e.battery_v, 2, 'V'), 'Battery')}
    </div></section>`;
  placeBox = null;
  if (box) {
    const img = card.querySelector('.viewer img'), el = card.querySelector('.bbox');
    placeBox = () => { // the box is in photo pixels; scale it to the image as drawn
      const k = img.clientWidth / img.naturalWidth;
      Object.assign(el.style, {left: `${img.offsetLeft + box[0] * k}px`, top: `${img.offsetTop + box[1] * k}px`,
        width: `${box[2] * k}px`, height: `${box[3] * k}px`,
        // turn the box around the photo's centre, the same way the tilt turns the photo
        transformOrigin: `${img.clientWidth / 2 - box[0] * k}px ${img.clientHeight / 2 - box[1] * k}px`});
    };
    img.complete ? placeBox() : img.addEventListener('load', placeBox);
  }
  card.querySelector('#tilt')?.addEventListener('input', ev => {
    tilt = Number(ev.target.value);
    ev.target.nextElementSibling.textContent = `${tilt.toLocaleString('en-GB')}°`;
    applyTilt();
    try { localStorage.setItem('traileye-tilt', String(tilt)); } catch {}
  });
}

function species(e, a) {
  const s = a.size_cm, unknown = a.species_tr === 'Unidentified';
  return `<div class="row"><b>${esc(a.species_tr)}${a.breed_tr ? ` — ${esc(a.breed_tr)}` : ''}</b><span>${esc(pct(a.confidence))}</span></div>
    ${unknown ? `<div class="sub small">Model label: ${esc(a.label)}</div>` : `<div class="sub"><i>${esc(a.scientific)}</i> · ${esc(a.group)}</div>`}
    <div class="sub">Height ≈ ${esc(num(s?.height, 0, 'cm'))} · Width ≈ ${esc(num(s?.width, 0, 'cm'))} · ${esc(meters(e.distance_mm))}</div>
    ${a.description ? `<p>${esc(a.description)}</p>` : ''}`;
}

function step(d) {
  const n = events.get(openId)?.photos.length;
  if (!n) return;
  const refocus = document.activeElement?.classList.contains('nav') && (d > 0 ? '.next' : '.prev');
  photoIdx = (photoIdx + d + n) % n;
  renderCard();
  if (refocus) card.querySelector(refocus)?.focus();
}

card.addEventListener('click', ev => {
  const r = card.getBoundingClientRect();
  const outside = ev.clientX < r.left || ev.clientX > r.right || ev.clientY < r.top || ev.clientY > r.bottom;
  if ((ev.target === card && outside) || ev.target.closest('.close')) card.close(); // backdrop or ✕
  else if (ev.target.closest('.prev')) step(-1);
  else if (ev.target.closest('.next')) step(1);
});
card.addEventListener('close', () => { openId = null; placeBox = null; });
document.addEventListener('keydown', ev => {
  if (openId && ev.key === 'ArrowLeft') step(-1);
  if (openId && ev.key === 'ArrowRight') step(1);
});
let swipeX = null;
card.addEventListener('pointerdown', ev => { swipeX = ev.target.closest('.viewer') ? ev.clientX : null; });
card.addEventListener('pointerup', ev => {
  if (swipeX !== null && Math.abs(ev.clientX - swipeX) > 40) step(ev.clientX < swipeX ? 1 : -1);
  swipeX = null;
});
addEventListener('resize', () => placeBox?.());

// ---------- analysis (browser side, stored once on the server) ----------
function maybeAnalyse(e) {
  if (e.analysis || !e.photos.length || started.has(e.id)) return false;
  const allIn = e.photos.length >= (e.photos_expected || 1);
  if (!allIn && Date.now() / 1000 - e.received_at < STALL_S) return false;
  // shortcut: photos arriving after the analysis are not re-analysed; delete analysis.json to redo it
  started.add(e.id);
  status.set(e.id, 'Queued for analysis…');
  queue = queue.then(() => runAnalysis(e.id));
  return true;
}

async function runAnalysis(id) {
  const gone = () => !events.has(id); // deleted while queued or running
  try {
    if (gone()) return;
    setStatus(id, 'Loading the model…');
    const [net, det] = await models();
    if (gone()) return;
    setStatus(id, 'Analysing…');
    const e = events.get(id), results = [];
    for (const url of e.photos) {
      const img = await loadImage(url);
      results.push({photo: photoNo(url), w: img.naturalWidth, h: img.naturalHeight,
        preds: await net.classify(img, 5), dets: await det.detect(img, 20, 0.4)});
    }
    if (gone()) return; // deleted during the analysis: do not post it
    const analysis = analyse(results, e.distance_mm);
    const r = await fetch(`/api/events/${encodeURIComponent(id)}/analysis`, {
      method: 'POST', headers: {'Content-Type': 'application/json'}, body: JSON.stringify(analysis)});
    if (r.status === 404 || gone()) return; // deleted on the server meanwhile
    if (!r.ok) throw new Error(`server returned ${r.status}`);
    status.delete(id);
    events.get(id).analysis = analysis; // the SSE echo brings the same; this covers a dropped stream
    render();
  } catch (err) {
    if (gone()) return;
    console.error(err);
    setStatus(id, `Analysis failed: ${err.message}`);
    setTimeout(() => started.delete(id), 60_000); // try again later, e.g. once internet is back
  }
}

let modelsPromise = null;
function models() {
  modelsPromise ??= (async () => {
    await loadScript(TFJS); // the two model bundles expect the global `tf`
    await Promise.all([loadScript(MOBILENET), loadScript(COCO_SSD)]);
    return Promise.all([window.mobilenet.load({version: 2, alpha: 1.0}), window.cocoSsd.load()]);
  })().catch(err => {
    console.error(err);
    modelsPromise = null;
    throw new Error('could not download the model (needs internet)');
  });
  return modelsPromise;
}

const loadScript = src => new Promise((ok, fail) => {
  const s = document.createElement('script');
  s.src = src;
  s.onload = ok;
  s.onerror = () => fail(new Error(src));
  document.head.append(s);
});

const loadImage = src => new Promise((ok, fail) => {
  const img = new Image();
  img.onload = () => ok(img);
  img.onerror = () => fail(new Error('could not open the photo'));
  img.src = src;
});

// ---------- small UI bits ----------
function setStatus(id, text) {
  status.set(id, text);
  render();
}

function setConn(ok) {
  $('#conn').textContent = ok ? 'Live' : 'Offline, retrying…';
  $('#conn').classList.toggle('off', !ok);
}

function toast(text) {
  const t = $('#toast');
  t.textContent = text;
  t.classList.add('show');
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => t.classList.remove('show'), 3000);
}

connect();
setInterval(() => { if ([...events.values()].some(maybeAnalyse)) render(); }, 10_000); // uploads that stalled mid-way
