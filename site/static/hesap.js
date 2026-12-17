// Pure functions (no DOM): label mapping, size estimate, picking the best result, English formatting.
// Tested with Node: test/hesap.test.mjs
import {SPECIES, LABELS, DOG_LABELS, DOG_BREEDS_TR, COCO_SPECIES} from './turler.js';

// ===== CALIBRATION: the camera's field of view (degrees). Measure it with the README steps and write it here. =====
export const HFOV_DEG = 55;
export const VFOV_DEG = 43;
// ====================================================================================================

export const DASH = '—';
const MIN_PROB = 0.1; // MobileNet guesses below this are noise
const NO_RANGE_MM = 8190; // VL53L0X "out of range"
const UNKNOWN = {species_tr: 'Unidentified', breed_tr: null, scientific: null, group: null, description: null};
const DOGS = new Set(DOG_LABELS);
const area = b => b[2] * b[3];

export function mapLabel(label) {
  const hit = LABELS[label];
  if (hit) return {label, ...SPECIES[hit[0]], breed_tr: hit[1]};
  if (DOGS.has(label)) {
    const en = label.split(',')[0];
    return {label, ...SPECIES.kopek, breed_tr: DOG_BREEDS_TR[en] ?? en[0].toUpperCase() + en.slice(1)};
  }
  return {label, ...UNKNOWN};
}

// PROTOKOL.md: height_cm = 2 × (distance_mm / 10) × tan(VFOV / 2) × (bbox_h / frame_h); width likewise with HFOV and bbox_w / frame_w.
export function sizeCm(distanceMm, bbox, frameW, frameH, hfovDeg = HFOV_DEG, vfovDeg = VFOV_DEG) {
  if (!bbox || !(distanceMm > 0 && distanceMm < NO_RANGE_MM) || !frameW || !frameH) return null;
  const span = (fovDeg, part, whole) => Math.round(2 * (distanceMm / 10) * Math.tan(fovDeg * Math.PI / 360) * part / whole);
  return {height: span(vfovDeg, bbox[3], frameH), width: span(hfovDeg, bbox[2], frameW)};
}

// Largest animal/person box from COCO-SSD detections ({bbox: [x, y, w, h], class, score}).
export function pickBox(dets) {
  let best = null;
  for (const d of dets) if (Object.hasOwn(COCO_SPECIES, d.class) && (!best || area(d.bbox) > area(best.bbox))) best = d;
  return best;
}

// COCO-SSD boxes can stick out of the photo (x < 0, x + w > width); the server rejects negatives
// and size_cm must use the visible part. Integers in, integers out.
export function clampBox([x, y, w, h], W, H) {
  const x0 = Math.min(Math.max(x, 0), W), y0 = Math.min(Math.max(y, 0), H);
  return [x0, y0, Math.max(0, Math.min(x + w, W) - x0), Math.max(0, Math.min(y + h, H) - y0)];
}

function guess(preds, box) {
  for (const p of preds) {
    const m = mapLabel(p.className);
    if (p.probability >= MIN_PROB && m.species_tr !== UNKNOWN.species_tr) return {...m, confidence: p.probability, known: 1};
  }
  if (box) return {label: box.class, ...SPECIES[COCO_SPECIES[box.class]], breed_tr: null, confidence: box.score, known: 1};
  return {...mapLabel(preds[0]?.className ?? null), confidence: preds[0]?.probability ?? null, known: 0};
}

// results: one per photo {photo, w, h, preds: MobileNet classify(), dets: COCO-SSD detect()}.
// Returns the body of POST /api/events/{id}/analysis, or null when there is nothing to analyse.
export function analyse(results, distanceMm) {
  let best = null, biggest = null;
  for (const r of results) {
    const box = pickBox(r.dets);
    const g = {...guess(r.preds, box), r, box};
    if (!best || g.known > best.known || (g.known === best.known && g.confidence > best.confidence)) best = g;
    if (box && (!biggest || area(box.bbox) > area(biggest.box.bbox))) biggest = g;
  }
  if (!best) return null;
  const used = best.box ? best : biggest ?? best; // size needs a box: the winning photo's, else the largest anywhere
  const bbox = used.box ? clampBox(used.box.bbox.map(Math.round), used.r.w, used.r.h) : null;
  return {
    label: best.label, species_tr: best.species_tr, breed_tr: best.breed_tr, scientific: best.scientific, group: best.group,
    confidence: best.confidence == null ? null : Math.round(best.confidence * 100) / 100,
    photo: used.r.photo,
    bbox,
    size_cm: sizeCm(distanceMm, bbox, used.r.w, used.r.h),
    description: best.description,
  };
}

// "Tabby cat", "Red fox", "Golden retriever dog"
export function chipText(a) {
  if (!a?.species_tr) return DASH;
  const species = a.species_tr.toLocaleLowerCase('en');
  if (!a.breed_tr) return a.species_tr;
  return a.breed_tr.toLocaleLowerCase('en').includes(species) ? a.breed_tr : `${a.breed_tr} ${species}`;
}

const isNum = v => typeof v === 'number' && Number.isFinite(v);
const dtf = o => new Intl.DateTimeFormat('en-GB', {timeZone: 'Europe/Istanbul', ...o});
const WEEKDAY = dtf({weekday: 'long'}), DATE = dtf({day: 'numeric', month: 'short', year: 'numeric'});
const CLOCK = dtf({hour: '2-digit', minute: '2-digit'}), PCT = new Intl.NumberFormat('en-GB', {style: 'percent'});

export const dateLong = t => isNum(t) && t > 0 ? `${WEEKDAY.format(t * 1000)} • ${DATE.format(t * 1000)} • ${CLOCK.format(t * 1000)}` : DASH;
export const dateShort = t => isNum(t) && t > 0 ? `${DATE.format(t * 1000)} · ${CLOCK.format(t * 1000)}` : DASH;
export const pct = v => isNum(v) ? PCT.format(v) : DASH;
export const meters = mm => isNum(mm) && mm > 0 && mm < NO_RANGE_MM ? num(mm / 1000, 2, 'm') : DASH;

// Date filter: from/to are <input type="date"> values ('YYYY-MM-DD' or ''), both ends inclusive, Istanbul days.
const DAY = dtf({year: 'numeric', month: '2-digit', day: '2-digit'});
const dayKey = t => { const p = Object.fromEntries(DAY.formatToParts(t * 1000).map(x => [x.type, x.value])); return `${p.year}-${p.month}-${p.day}`; };
export const inRange = (t, from, to) => (!from && !to) || (isNum(t) && (!from || dayKey(t) >= from) && (!to || dayKey(t) <= to));

export function num(v, digits = 0, unit = '') {
  if (!isNum(v)) return DASH;
  const s = new Intl.NumberFormat('en-GB', {minimumFractionDigits: digits, maximumFractionDigits: digits, useGrouping: false}).format(v);
  return unit ? `${s} ${unit}` : s;
}
