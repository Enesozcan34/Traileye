// Run from the site folder: node test/hesap.test.mjs
import assert from 'node:assert/strict';
import {mapLabel, sizeCm, pickBox, clampBox, analyse, chipText, dateLong, num, pct, meters, inRange, DASH} from '../static/hesap.js';
import {SPECIES, LABELS, DOG_LABELS} from '../static/turler.js';

// label mapping
assert.deepEqual(
  [mapLabel('tabby, tabby cat').species_tr, mapLabel('tabby, tabby cat').breed_tr, mapLabel('tabby, tabby cat').group],
  ['Cat', 'Tabby', 'Mammal']);
assert.equal(mapLabel('porcupine, hedgehog').species_tr, 'Hedgehog');
assert.equal(mapLabel('red fox, Vulpes vulpes').breed_tr, 'Red fox');
assert.equal(mapLabel('box turtle, box tortoise').group, 'Reptile');
assert.deepEqual([mapLabel('golden retriever').species_tr, mapLabel('golden retriever').breed_tr], ['Dog', 'Golden retriever']);
assert.equal(mapLabel('German shepherd, German shepherd dog, German police dog, alsatian').breed_tr, 'German shepherd');
assert.equal(mapLabel('mouse, computer mouse').species_tr, 'Unidentified'); // the device, not the animal
assert.equal(mapLabel('mouse, computer mouse').label, 'mouse, computer mouse');
assert.equal(DOG_LABELS.length, 118);
for (const [label, [key]] of Object.entries(LABELS)) assert.ok(SPECIES[key], `${label} -> ${key} missing`);
for (const s of Object.values(SPECIES)) assert.ok(s.species_tr && s.scientific && s.group && s.description);

// size: protocol formula, 1240 mm, box 520x610 px in 1600x1200
const s = sizeCm(1240, [412, 300, 520, 610], 1600, 1200);
assert.equal(s.height, Math.round(2 * 124 * Math.tan(21.5 * Math.PI / 180) * 610 / 1200)); // 50
assert.equal(s.width, Math.round(2 * 124 * Math.tan(27.5 * Math.PI / 180) * 520 / 1600)); // 42
assert.deepEqual(s, {height: 50, width: 42});
for (const d of [-1, 0, 8190, null, undefined]) assert.equal(sizeCm(d, [0, 0, 10, 10], 100, 100), null);
assert.equal(sizeCm(1240, null, 1600, 1200), null);

// box: largest animal/person only
const cat = {bbox: [0, 0, 100, 100], class: 'cat', score: 0.9};
const car = {bbox: [0, 0, 900, 900], class: 'car', score: 0.99};
const person = {bbox: [0, 0, 200, 300], class: 'person', score: 0.8};
assert.equal(pickBox([car, cat]), cat);
assert.equal(pickBox([cat, person, car]), person);
assert.equal(pickBox([car]), null);

// analyse: best label over photos, box from the winning photo, else largest elsewhere, COCO fallback for people
const p = (photo, preds, dets) => ({photo, w: 1600, h: 1200, preds, dets});
let a = analyse([
  p(1, [{className: 'tabby, tabby cat', probability: 0.41}], [cat]),
  p(2, [{className: 'tabby, tabby cat', probability: 0.873}], [{...cat, bbox: [412.4, 300, 520, 610]}]),
], 1240);
assert.deepEqual(a, {
  label: 'tabby, tabby cat', species_tr: 'Cat', breed_tr: 'Tabby', scientific: 'Felis catus', group: 'Mammal',
  confidence: 0.87, photo: 2, bbox: [412, 300, 520, 610], size_cm: {height: 50, width: 42},
  description: SPECIES.kedi.description,
});
a = analyse([p(1, [{className: 'Egyptian cat', probability: 0.9}], []), p(3, [{className: 'jersey, T-shirt, tee shirt', probability: 0.5}], [cat])], -1);
assert.deepEqual([a.breed_tr, a.photo, a.bbox, a.size_cm], ['Egyptian cat', 3, [0, 0, 100, 100], null]);
a = analyse([p(1, [{className: 'jersey, T-shirt, tee shirt', probability: 0.7}, {className: 'tabby, tabby cat', probability: 0.05}], [person])], 2000);
assert.deepEqual([a.species_tr, a.label, a.confidence, a.size_cm.height], ['Human', 'person', 0.8, 39]);
a = analyse([p(1, [{className: 'park bench', probability: 0.6}], [])], 2000);
assert.deepEqual([a.species_tr, a.label, a.bbox, a.size_cm, a.photo], ['Unidentified', 'park bench', null, null, 1]);
assert.equal(analyse([], 1000), null);

// box clamped to the photo: the server rejects negatives, size uses the visible part
assert.deepEqual(clampBox([-12, 30, 500, 400], 400, 300), [0, 30, 400, 270]);
assert.deepEqual(clampBox([10, 20, 100, 50], 400, 300), [10, 20, 100, 50]);
assert.deepEqual(clampBox([450, -5, 20, 3], 400, 300), [400, 0, 0, 0]);
a = analyse([p(1, [{className: 'tabby, tabby cat', probability: 0.9}], [{...cat, bbox: [-12.4, -3, 1700, 600]}])], 1240);
assert.deepEqual(a.bbox, [0, 0, 1600, 597]);
assert.ok(a.bbox.every(v => v >= 0) && a.size_cm.width > 0);

// English text
assert.equal(chipText({species_tr: 'Cat', breed_tr: 'Tabby'}), 'Tabby cat');
assert.equal(chipText({species_tr: 'Cat', breed_tr: 'Persian cat'}), 'Persian cat');
assert.equal(chipText({species_tr: 'Fox', breed_tr: 'Red fox'}), 'Red fox');
assert.equal(chipText({species_tr: 'Hedgehog', breed_tr: null}), 'Hedgehog');
assert.equal(dateLong(Date.UTC(2025, 11, 16, 14, 42) / 1000), 'Tuesday • 16 Dec 2025 • 17:42');
assert.equal(dateLong(null), DASH);
assert.equal(num(18.4, 1, '°C'), '18.4 °C');
assert.equal(num(1012.6, 0, 'hPa'), '1013 hPa');
assert.equal(num(null, 1, '°C'), DASH);
assert.equal(num(undefined), DASH);
assert.equal(pct(0.87), '87%');
assert.equal(meters(1240), '1.24 m');
assert.equal(meters(-1), DASH);
assert.equal(meters(8190), DASH);

// date filter: Istanbul days (UTC+3), both ends inclusive, empty = open
const late = Date.UTC(2025, 11, 16, 21, 30) / 1000; // 17 Dec 00:30 in Istanbul
const prev = Date.UTC(2025, 11, 16, 20, 59) / 1000; // 16 Dec 23:59
assert.equal(inRange(late, '2025-12-17', '2025-12-17'), true);
assert.equal(inRange(prev, '2025-12-17', '2025-12-17'), false);
assert.equal(inRange(prev, '2025-12-16', ''), true);
assert.equal(inRange(late, '', '2025-12-16'), false);
assert.equal(inRange(late, '2025-12-18', ''), false);
assert.equal(inRange(late, '', ''), true);
assert.equal(inRange(null, '2025-12-01', ''), false);

console.log('hesap.test: all passed');
