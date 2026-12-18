// The Draw tab, for drawing pictures and animations

import { app } from './app.js';
import { $, el, notify, confirmDialog, promptDialog } from './dom.js';
import { LEDS, LED_COUNT, OUTER, INNER, BUTTONS, VIEW } from './badge-layout.js';
import { encodeGif, encodePng } from './image-encode.js';
import { canUpload, uploadFiles } from './media.js';
import { PREVIEW_MAX } from './badge.js';
import { FORMATS, formatBytes } from './formats.js';
import { badgeFrames } from './image-resize.js';
import { pickColor as openPicker } from './color-picker.js';
import { randomPalette } from './palette-gen.js';

const STORAGE_KEY = 'cool-s-drawing';
const PALETTES_KEY = 'cool-s-palettes';
const LIVE_KEY = 'cool-s-live';
const OLD_CUSTOM_KEY = 'cool-s-colors'; // one palette, before there were several
const MAX_CUSTOM = 10;
const MAX_PALETTES = 50;
const RANDOM_COUNT = 5;
const MAX_FRAMES = 300;
const MAX_UNDO = 100;
// frame delays in ms
const MIN_DELAY = 20;
const MAX_DELAY = 10000;
const CELL = 5; // mm, the touch target around each LED; neighbours are 5.4 mm apart or more

const SWATCHES = [
  ['Off', 0x000000], ['White', 0xffffff], ['Red', 0xff0000], ['Orange', 0xff6a00],
  ['Yellow', 0xffd000], ['Green', 0x00ff40], ['Cyan', 0x00e0ff], ['Blue', 0x0030ff],
  ['Purple', 0x8a00ff], ['Pink', 0xff2a8a],
];

const SVG_NS = 'http://www.w3.org/2000/svg';
const hex = (color) => `#${color.toString(16).padStart(6, '0')}`;
const blank = () => new Array(LED_COUNT).fill(0);

let frames = [blank()];
let current = 0;
let delay = 200;
let name = 'drawing';
let color = 0xff0000;
// Named palettes of up to MAX_CUSTOM colours. `generated` marks a random one that was not edited.
let palettes = [];
let active = 0;
const palette = () => palettes[active];
// the palette colour being edited, or null
let selectedSlot = null;
let undoStack = [];
let redoStack = [];
let playing = null;
let shown = null; // the frame on the badge model, differs from `current` while playing
let painting = false;
let strokeChanged = false;
let uploading = false;
// live preview setting
let live = true;
let liveSent = []; // what the badge shows; unknown (undefined) until sent
let liveSending = false;
let liveDone = Promise.resolve();
// The badge is playing the animation itself, so no pixels are sent.
let badgeHold = false;
let badgeSession = null; // resolves to whether the badge got the preview
let badgeEnded = Promise.resolve();

const cells = [];
const glow = document.createElement('canvas');
const outer = new Path2D(OUTER);
const inner = new Path2D(INNER);
const CASE = '#c9ced6';
const LINES = '#1d2026';
const thumbs = [];
let renderQueued = false;

// state

function load() {
  try {
    const saved = JSON.parse(localStorage.getItem(STORAGE_KEY));
    const valid = (frame) => Array.isArray(frame) && frame.length === LED_COUNT &&
      frame.every((c) => Number.isInteger(c) && c >= 0 && c <= 0xffffff);
    if (Array.isArray(saved?.frames) && saved.frames.length && saved.frames.every(valid)) {
      frames = saved.frames.slice(0, MAX_FRAMES);
    }
    if (Number.isInteger(saved?.delay)) delay = clampDelay(saved.delay);
    if (typeof saved?.name === 'string') name = saved.name;
    if (Number.isInteger(saved?.color)) color = saved.color & 0xffffff;
  } catch {
    // nothing saved, or storage is blocked
  }
}

function save() {
  try {
    localStorage.setItem(STORAGE_KEY, JSON.stringify({ frames, delay, name, color }));
  } catch {
    // storage is full or blocked
  }
}

// Opens a PNG or GIF from the badge. Can be undone.
export async function editImage(folder, file) {
  $('#tab-draw').click();
  let data = null;
  await app.run(async () => {
    data = await app.badge.download(folder, file);
  });
  if (!data) return;
  let picture;
  try {
    const size = FORMATS[folder].inspect(data);
    if (!size) throw new Error(`It is not a valid ${FORMATS[folder].label} image.`);
    picture = await badgeFrames(data, folder, size);
  } catch (error) {
    notify(`${file} could not be opened: ${error.message}`, 'error');
    return;
  }

  stop();
  remember();
  frames = picture.frames.slice(0, MAX_FRAMES);
  current = 0;
  name = file.replace(/\.(png|gif)$/i, '');
  $('#draw-name').value = name;
  // use the most common delay for the whole animation
  if (folder === 'gif') {
    const counts = new Map();
    for (const value of picture.delays) counts.set(value, (counts.get(value) ?? 0) + 1);
    const [common] = [...counts].sort((a, b) => b[1] - a[1])[0];
    delay = clampDelay(common * 10);
    $('#draw-delay').value = delay;
    if (counts.size > 1) notify(`${file} had frames of different lengths, they now all last ${delay} ms.`);
  }
  if (picture.frames.length > MAX_FRAMES) {
    notify(`${file} has ${picture.frames.length} frames, the first ${MAX_FRAMES} were opened.`);
  }
  changed(true);
}

function clampDelay(value) {
  return Math.min(MAX_DELAY, Math.max(MIN_DELAY, Math.round(value / 10) * 10));
}

function snapshot() {
  return { frames: frames.map((frame) => frame.slice()), current };
}

function remember() {
  undoStack.push(snapshot());
  if (undoStack.length > MAX_UNDO) undoStack.shift();
  redoStack = [];
}

function restore(from, to) {
  const state = from.pop();
  if (!state) return;
  stop();
  to.push(snapshot());
  ({ frames, current } = state);
  changed(true);
}

// edits apply to the current frame, so stop playback first
function edit(change, structure = false) {
  stop();
  remember();
  change();
  changed(structure);
}

function changed(structure = false) {
  shown = null;
  save();
  if (structure) renderFrames();
  else drawThumb(current);
  update();
  queueRender();
}

// badge model

function buildStage() {
  const svg = $('#draw-leds');
  svg.setAttribute('viewBox', `${VIEW.x} ${VIEW.y} ${VIEW.width} ${VIEW.height}`);
  $('#draw-stage').style.aspectRatio = `${VIEW.width} / ${VIEW.height}`;

  // strokes can start anywhere on the badge
  const area = document.createElementNS(SVG_NS, 'path');
  area.setAttribute('class', 'badge-area');
  area.setAttribute('d', OUTER);
  svg.append(area);

  LEDS.forEach(([x, y], i) => {
    const cell = document.createElementNS(SVG_NS, 'rect');
    cell.setAttribute('class', 'led-cell');
    cell.setAttribute('x', x - CELL / 2);
    cell.setAttribute('y', y - CELL / 2);
    cell.setAttribute('width', CELL);
    cell.setAttribute('height', CELL);
    cell.setAttribute('rx', 0.6);
    cell.setAttribute('role', 'button');
    cell.setAttribute('tabindex', i === 0 ? '0' : '-1');
    cell.dataset.index = i;
    svg.append(cell);
    cells.push(cell);
  });

  // Only touches on the badge draw, others scroll. Not every browser supports touch-action on SVG shapes.
  svg.addEventListener('touchstart', (event) => {
    if (onBadge(event.target)) event.preventDefault();
  }, { passive: false });

  svg.addEventListener('pointerdown', (event) => {
    if (!onBadge(event.target) || event.button !== 0) return;
    const index = cellAt(event.clientX, event.clientY);
    event.preventDefault();
    if (index !== null) focusCell(index);
    if (event.altKey || picking) {
      if (index !== null) pickColor(index);
      return;
    }
    stop();
    remember();
    painting = true;
    strokeChanged = false;
    svg.setPointerCapture(event.pointerId);
    if (index !== null) paint(index);
  });
  svg.addEventListener('pointermove', (event) => {
    if (!painting) return;
    // coalesced events catch LEDs a fast swipe would skip
    for (const point of event.getCoalescedEvents?.() ?? [event]) {
      const index = cellAt(point.clientX, point.clientY);
      if (index !== null) paint(index);
    }
  });
  const end = () => {
    if (!painting) return;
    painting = false;
    if (strokeChanged) changed();
    else undoStack.pop(); // the stroke changed nothing
  };
  svg.addEventListener('pointerup', end);
  svg.addEventListener('pointercancel', end);
  svg.addEventListener('lostpointercapture', end);

  svg.addEventListener('keydown', (event) => {
    const index = Number(event.target.dataset?.index);
    if (!Number.isInteger(index)) return;
    const step = { ArrowRight: 1, ArrowDown: 1, ArrowLeft: -1, ArrowUp: -1 }[event.key];
    if (step) {
      event.preventDefault();
      focusCell((index + step + LED_COUNT) % LED_COUNT, true);
    } else if (event.key === 'Enter' || event.key === ' ') {
      event.preventDefault();
      if (picking) pickColor(index);
      else edit(() => { frames[current][index] = color; });
    }
  });

  new ResizeObserver(queueRender).observe($('#draw-stage'));
}

const onBadge = (target) => Boolean(target?.closest?.('.led-cell, .badge-area'));

function cellAt(x, y) {
  const target = document.elementFromPoint(x, y);
  const index = Number(target?.dataset?.index);
  return target?.classList?.contains('led-cell') && Number.isInteger(index) ? index : null;
}

function focusCell(index, move = false) {
  cells.forEach((cell, i) => cell.setAttribute('tabindex', i === index ? '0' : '-1'));
  if (move) cells[index].focus();
}

function paint(index) {
  if (frames[current][index] === color) return;
  frames[current][index] = color;
  strokeChanged = true;
  queueRender();
}

// from the frame shown, also during playback
function pickColor(index) {
  setPicking(false);
  selectedSlot = null;
  setColor(frames[shown ?? current][index]);
}

// The next LED touched is picked instead of painted.
let picking = false;

function setPicking(on) {
  picking = on;
  $('#draw-pipette').setAttribute('aria-pressed', String(on));
  $('#draw-stage').classList.toggle('picking', on);
}

function queueRender() {
  syncLive();
  if (renderQueued) return;
  renderQueued = true;
  requestAnimationFrame(() => {
    renderQueued = false;
    renderStage();
  });
}

// Draws each LED as a soft patch of light, as seen through the frosted case.
function renderStage() {
  const canvas = $('#draw-glow');
  const box = canvas.getBoundingClientRect();
  if (!box.width || !box.height) return;
  const ratio = window.devicePixelRatio || 1;
  canvas.width = Math.round(box.width * ratio);
  canvas.height = Math.round(box.height * ratio);

  const ctx = canvas.getContext('2d');
  // same scaling as the SVG's xMidYMid meet
  const scale = Math.min(canvas.width / VIEW.width, canvas.height / VIEW.height);
  const offsetX = (canvas.width - VIEW.width * scale) / 2 - VIEW.x * scale;
  const offsetY = (canvas.height - VIEW.height * scale) / 2 - VIEW.y * scale;
  ctx.setTransform(scale, 0, 0, scale, offsetX, offsetY);

  const frame = frames[shown ?? current];

  ctx.fillStyle = '#25282e';
  for (const [x, y] of BUTTONS) ctx.fillRect(x - 1.6, y - 3, 3.2, 6);

  // the lines of the S
  ctx.fillStyle = LINES;
  ctx.fill(outer);
  ctx.fillStyle = CASE;
  ctx.fill(inner);

  ctx.save();
  ctx.clip(inner);
  // unlit LEDs show through faintly
  ctx.fillStyle = 'rgb(40 44 52 / 14%)';
  for (const [x, y] of LEDS) ctx.fillRect(x - 1.75, y - 1.75, 3.5, 3.5);

  glow.width = canvas.width;
  glow.height = canvas.height;
  const light = glow.getContext('2d');
  light.setTransform(scale, 0, 0, scale, offsetX, offsetY);
  light.globalCompositeOperation = 'lighter';
  LEDS.forEach(([x, y], i) => {
    const c = frame[i];
    const peak = Math.max(c >> 16, (c >> 8) & 0xff, c & 0xff);
    if (!peak) return;
    // dim colours are drawn as transparent full colours
    const strength = peak / 255;
    const r = Math.round(((c >> 16) * 255) / peak);
    const g = Math.round((((c >> 8) & 0xff) * 255) / peak);
    const b = Math.round(((c & 0xff) * 255) / peak);
    const gradient = light.createRadialGradient(x, y, 0, x, y, 7.5);
    gradient.addColorStop(0, `rgb(${r} ${g} ${b} / ${strength})`);
    gradient.addColorStop(0.3, `rgb(${r} ${g} ${b} / ${0.75 * strength})`);
    gradient.addColorStop(1, `rgb(${r} ${g} ${b} / 0)`);
    light.fillStyle = gradient;
    light.fillRect(x - 7.5, y - 7.5, 15, 15);

    const core = light.createRadialGradient(x, y, 0, x, y, 2.6);
    core.addColorStop(0, `rgb(255 255 255 / ${0.55 * strength})`);
    core.addColorStop(1, 'rgb(255 255 255 / 0)');
    light.fillStyle = core;
    light.fillRect(x - 2.6, y - 2.6, 5.2, 5.2);
  });

  ctx.setTransform(1, 0, 0, 1, 0, 0);
  ctx.filter = `blur(${Math.max(1, 0.6 * scale)}px)`;
  ctx.drawImage(glow, 0, 0);
  ctx.filter = 'none';
  ctx.restore();

  frame.forEach((c, i) => {
    cells[i].setAttribute('aria-label', `LED ${i + 1}, ${c ? hex(c) : 'off'}`);
  });
}

// live preview

// only while the Draw tab is open
function liveAvailable() {
  return app.ready && !app.busy && !$('#panel-draw').hidden;
}

// Sends changed pixels one at a time, always from the newest state, so nothing queues up.
function syncLive() {
  if (!live || liveSending || badgeHold) return;
  liveSending = true;
  liveDone = sendLive();
}

async function sendLive() {
  try {
    while (live && !badgeHold && liveAvailable()) {
      const target = frames[shown ?? current];
      const index = target.findIndex((c, i) => liveSent[i] !== c);
      if (index < 0) break;
      const c = target[index];
      await app.badge.showPixel(index, c);
      liveSent[index] = c;
    }
  } catch (error) {
    if (app.smp.connected) {
      notify(`Live preview stopped: ${error.message}`, 'error');
      setLive(false);
    }
  } finally {
    liveSending = false;
  }
}

function setLive(on) {
  live = on;
  liveSent = [];
  $('#draw-live').checked = on;
  syncLive();
}

// frames

function drawThumb(index) {
  const canvas = thumbs[index];
  if (!canvas) return;
  const ctx = canvas.getContext('2d');
  const scale = canvas.width / VIEW.width;
  ctx.setTransform(1, 0, 0, 1, 0, 0);
  ctx.clearRect(0, 0, canvas.width, canvas.height);
  ctx.setTransform(scale, 0, 0, scale, -VIEW.x * scale, -VIEW.y * scale);
  ctx.fillStyle = LINES;
  ctx.fill(outer);
  ctx.fillStyle = CASE;
  ctx.fill(inner);
  LEDS.forEach(([x, y], i) => {
    const c = frames[index][i];
    ctx.fillStyle = c ? hex(c) : 'rgb(40 44 52 / 18%)';
    ctx.beginPath();
    ctx.arc(x, y, c ? 3.2 : 1.6, 0, Math.PI * 2);
    ctx.fill();
  });
}

function renderFrames() {
  thumbs.length = 0;
  const items = frames.map((_, i) => {
    const canvas = el('canvas', { width: 36, height: 93 });
    thumbs.push(canvas);
    drawThumb(i);
    const button = el('button', { type: 'button', 'aria-label': `Frame ${i + 1}` }, canvas, el('span', {}, String(i + 1)));
    button.addEventListener('click', () => {
      stop();
      current = i;
      changed(true);
    });
    return el('li', {}, button);
  });
  $('#draw-frames').replaceChildren(...items);
  markFrames();
}

function markFrames() {
  const active = shown ?? current;
  [...$('#draw-frames').children].forEach((item, i) => {
    const button = item.firstElementChild;
    if (i === current) button.setAttribute('aria-current', 'true');
    else button.removeAttribute('aria-current');
    button.classList.toggle('showing', playing !== null && i === active);
  });
  // scrollIntoView would also scroll the page
  const list = $('#draw-frames');
  const selected = list.children[playing !== null ? active : current];
  if (!selected) return;
  const left = selected.offsetLeft;
  const right = left + selected.offsetWidth;
  if (left < list.scrollLeft) list.scrollLeft = left;
  else if (right > list.scrollLeft + list.clientWidth) list.scrollLeft = right - list.clientWidth;
}

// The badge plays the animation as a GIF, as sending pixels would be too slow.
function startBadgePreview() {
  const data = encodeGif(frames, delay / 10);
  const ended = badgeEnded;
  badgeHold = true;
  badgeSession = (async () => {
    // wait for the previous preview and pending pixels
    await ended;
    await liveDone;
    if (data.length > PREVIEW_MAX) {
      throw new Error(
        `This animation (${formatBytes(data.length)}) is too long to preview on the badge, ` +
        `which holds ${formatBytes(PREVIEW_MAX)}. It only plays here.`,
      );
    }
    await app.badge.previewGif(data);
    return true;
  })().catch((error) => {
    if (app.smp.connected) notify(error.message, 'error');
    return false;
  });
}

function endBadgePreview() {
  const session = badgeSession;
  if (!session) return;
  badgeSession = null;
  badgeEnded = session
    .then((started) => (started && app.smp.connected ? app.badge.endPreview() : null))
    .catch(() => {})
    .then(() => {
      // unless playback was started again
      if (badgeSession) return;
      badgeHold = false;
      liveSent = [];
      syncLive();
    });
}

function play() {
  if (playing !== null) {
    stop();
    return;
  }
  if (live && liveAvailable()) startBadgePreview();
  shown = current;
  const step = () => {
    shown = (shown + 1) % frames.length;
    markFrames();
    queueRender();
    playing = setTimeout(step, delay);
  };
  playing = setTimeout(step, delay);
  update();
}

function stop() {
  if (playing === null) return;
  endBadgePreview();
  clearTimeout(playing);
  playing = null;
  shown = null;
  markFrames();
  queueRender();
  update();
}

// colour

function setColor(value) {
  color = value;
  $('#draw-color').style.setProperty('--well', hex(color));
  for (const swatch of $('#draw-swatches').children) {
    swatch.setAttribute('aria-pressed', String(selectedSlot === null && Number(swatch.dataset.color) === color));
  }
  for (const swatch of $('#draw-custom').querySelectorAll('.swatch[data-slot]')) {
    swatch.setAttribute('aria-pressed', String(Number(swatch.dataset.slot) === selectedSlot));
  }
  $('#draw-stage').style.setProperty('--paint', hex(color));
  save();
}

function buildSwatches() {
  const swatches = SWATCHES.map(([label, value]) => {
    const swatch = el('button', {
      type: 'button', className: 'swatch', title: label, 'aria-label': label, 'aria-pressed': 'false',
    });
    swatch.dataset.color = value;
    swatch.style.setProperty('--swatch', hex(value));
    swatch.addEventListener('click', () => {
      selectedSlot = null;
      setColor(value);
    });
    return swatch;
  });
  $('#draw-swatches').replaceChildren(...swatches);
}

const isColor = (c) => Number.isInteger(c) && c >= 0 && c <= 0xffffff;

function loadPalettes() {
  try {
    const saved = JSON.parse(localStorage.getItem(PALETTES_KEY));
    if (Array.isArray(saved?.palettes)) {
      palettes = saved.palettes
        .filter((p) => typeof p?.name === 'string' && Array.isArray(p.colors))
        .slice(0, MAX_PALETTES)
        .map((p) => ({ name: p.name, colors: p.colors.filter(isColor).slice(0, MAX_CUSTOM), generated: p.generated === true }));
      if (Number.isInteger(saved.active)) active = saved.active;
    } else {
      const old = JSON.parse(localStorage.getItem(OLD_CUSTOM_KEY));
      if (Array.isArray(old) && old.some(isColor)) {
        palettes = [{ name: 'My colors', colors: old.filter(isColor).slice(0, MAX_CUSTOM), generated: false }];
      }
    }
  } catch {
    // nothing saved, or storage is blocked
  }
  if (!palettes.length) palettes = [{ name: 'Palette 1', colors: [], generated: false }];
  active = Math.min(Math.max(active, 0), palettes.length - 1);
}

function savePalettes() {
  try {
    localStorage.setItem(PALETTES_KEY, JSON.stringify({ palettes, active }));
    localStorage.removeItem(OLD_CUSTOM_KEY);
  } catch {
    // storage is full or blocked
  }
}

function paletteChanged(scheme = '') {
  if (selectedSlot !== null && selectedSlot >= palette().colors.length) selectedSlot = null;
  $('#palette-scheme').textContent = scheme;
  savePalettes();
  buildCustom();
}

// Selects a palette colour for painting and editing.
function selectSlot(slot) {
  selectedSlot = slot;
  setColor(palette().colors[slot]);
}

// The selected palette colour changes with the paint colour.
async function changeColor() {
  const slot = selectedSlot;
  const live = (value) => {
    setColor(value);
    if (slot === null || slot !== selectedSlot) return;
    palette().colors[slot] = value;
    const swatch = $('#draw-custom').querySelector(`[data-slot="${slot}"]`);
    swatch.dataset.color = value;
    swatch.style.setProperty('--swatch', hex(value));
  };
  const title = slot === null ? 'Paint color' : `Color ${slot + 1} of ${palette().name}`;
  const picked = await openPicker(color, title, { removable: slot !== null, input: live });
  if (picked === null || slot === null) return;
  if (picked === 'delete') {
    palette().colors.splice(slot, 1);
    selectedSlot = null;
  }
  palette().generated = false;
  paletteChanged();
}

async function addCustom() {
  const picked = await openPicker(color, `New color in ${palette().name}`);
  if (picked === null || palette().colors.length >= MAX_CUSTOM) return;
  palette().colors.push(picked);
  palette().generated = false;
  selectedSlot = palette().colors.length - 1;
  paletteChanged();
  setColor(picked);
}

async function randomizePalette() {
  const current = palette();
  // ask before replacing a palette that was edited by hand
  if (current.colors.length && !current.generated &&
      !(await confirmDialog(`Replace the colors of ${current.name}?`,
        'Random fills this palette with new colors. To keep these, make a new palette first.', 'Replace'))) return;
  const { name, colors } = randomPalette(current.colors.length >= 3 ? current.colors.length : RANDOM_COUNT);
  current.colors = colors;
  current.generated = true;
  selectedSlot = null;
  paletteChanged(`${name} colors. Press Random again for others.`);
}

function nameProblem(value, except = null) {
  if (value.length > 40) return 'Up to 40 characters.';
  if (palettes.some((p) => p !== except && p.name.toLowerCase() === value.toLowerCase())) return 'Another palette has this name.';
  return '';
}

function freeName() {
  let n = palettes.length + 1;
  while (palettes.some((p) => p.name === `Palette ${n}`)) n++;
  return `Palette ${n}`;
}

async function newPalette() {
  const value = await promptDialog('New palette', 'Name', freeName(), 'Create', (v) => nameProblem(v));
  if (value === null || palettes.length >= MAX_PALETTES) return;
  palettes.push({ name: value, colors: [], generated: false });
  active = palettes.length - 1;
  selectedSlot = null;
  paletteChanged();
}

async function renamePalette() {
  const current = palette();
  const value = await promptDialog('Rename palette', 'Name', current.name, 'Rename', (v) => nameProblem(v, current));
  if (value === null) return;
  current.name = value;
  paletteChanged();
}

async function deletePalette() {
  const current = palette();
  const what = current.colors.length ? ` and its ${current.colors.length} colors` : '';
  if (!(await confirmDialog(`Delete ${current.name}?`, `This removes the palette${what}.`, 'Delete'))) return;
  palettes.splice(active, 1);
  if (!palettes.length) palettes.push({ name: 'Palette 1', colors: [], generated: false });
  active = Math.min(active, palettes.length - 1);
  selectedSlot = null;
  paletteChanged();
}

async function clearPalette() {
  const current = palette();
  const count = current.colors.length === 1 ? 'its color' : `all ${current.colors.length} colors`;
  if (!(await confirmDialog(`Clear ${current.name}?`, `This removes ${count}. The palette itself stays.`, 'Clear'))) return;
  current.colors = [];
  current.generated = false;
  paletteChanged();
}

function buildCustom() {
  const { colors } = palette();
  const add = $('#draw-custom-add');
  const swatches = colors.map((value, slot) => {
    const label = `Color ${slot + 1}, ${hex(value)}`;
    const swatch = el('button', {
      type: 'button', className: 'swatch', title: label, 'aria-label': label, 'aria-pressed': 'false',
    });
    swatch.dataset.color = value;
    swatch.dataset.slot = slot;
    swatch.style.setProperty('--swatch', hex(value));
    swatch.addEventListener('click', () => selectSlot(slot));
    return swatch;
  });
  $('#draw-custom').replaceChildren(...swatches, add);
  $('#draw-custom').setAttribute('aria-label', `Colors of ${palette().name}`);
  add.disabled = colors.length >= MAX_CUSTOM;
  add.title = add.disabled ? `Up to ${MAX_CUSTOM} colors in a palette` : 'Add a color';

  const select = $('#palette-set');
  select.replaceChildren(...palettes.map((p, i) => el('option', { value: String(i), textContent: p.name })));
  select.value = String(active);
  $('#palette-new').disabled = palettes.length >= MAX_PALETTES;
  $('#draw-custom-clear').hidden = !colors.length;
  // nothing to delete if the only palette is empty
  $('#palette-delete').hidden = palettes.length === 1 && !colors.length;
  setColor(color);
}

// output

function fileFor() {
  const animated = frames.length > 1;
  return {
    animated,
    folder: animated ? 'gif' : 'png',
    filename: `${name.trim().replace(/\.(png|gif)$/i, '') || 'drawing'}.${animated ? 'gif' : 'png'}`,
  };
}

async function encode() {
  const { animated, folder, filename } = fileFor();
  const data = animated ? encodeGif(frames, delay / 10) : await encodePng(frames[0]);
  return { folder, filename, data };
}

async function upload() {
  stop();
  const { folder, filename, data } = await encode();
  uploading = true;
  // ending the preview later would stop the one shown by the upload
  await badgeEnded;
  await liveDone;
  update();
  try {
    await uploadFiles([new File([data], filename)], { folder, progress: showProgress });
  } finally {
    uploading = false;
    update();
  }
}

async function download() {
  const { folder, filename, data } = await encode();
  const url = URL.createObjectURL(new Blob([data], { type: `image/${folder}` }));
  const link = el('a', { href: url, download: filename });
  document.body.append(link);
  link.click();
  link.remove();
  setTimeout(() => URL.revokeObjectURL(url), 1000);
}

function showProgress(text, value = 0) {
  $('#draw-progress').hidden = text === null;
  if (text === null) return;
  $('#draw-progress-label').textContent = text;
  $('#draw-progress-bar').value = value;
}

function update() {
  const { animated, folder } = fileFor();
  $('#draw-format').textContent = animated
    ? `${frames.length} frames: saves as an animation in /gif.`
    : 'One frame: saves as a picture in /png. Add frames to make an animation.';
  $('#draw-upload').textContent = `Upload ${animated ? 'GIF' : 'PNG'} to badge`;
  $('#draw-upload').disabled = uploading || !canUpload();
  $('#draw-upload').title = app.ready ? '' : 'Connect a badge first';
  $('#draw-download').textContent = `Download .${folder}`;

  $('#draw-live').disabled = !app.ready;
  $('#draw-live-hint').textContent = !app.ready
    ? 'Connect a badge to see the drawing on it as you paint.'
    : live
      ? 'The badge shows the frame you are editing, and Play runs the animation on it without saving it. ' +
        'It keeps the last picture until you press one of its buttons.'
      : 'Show the frame you are editing on the badge. Nothing is saved on it.';
  syncLive();

  $('#draw-play').textContent = playing !== null ? 'Stop' : 'Play';
  $('#draw-play').disabled = frames.length < 2;
  $('#draw-undo').disabled = !undoStack.length;
  $('#draw-redo').disabled = !redoStack.length;
  $('#frame-add').disabled = frames.length >= MAX_FRAMES;
  $('#frame-copy').disabled = frames.length >= MAX_FRAMES;
  $('#frame-earlier').disabled = current === 0;
  $('#frame-later').disabled = current === frames.length - 1;
  $('#frame-delete').disabled = frames.length < 2;
  $('#draw-frames-count').textContent = `${current + 1} of ${frames.length}`;
}

export function setupDraw() {
  load();
  buildStage();
  buildSwatches();
  loadPalettes();
  buildCustom();
  renderFrames();

  $('#draw-color').addEventListener('click', changeColor);
  $('#draw-custom-add').addEventListener('click', addCustom);
  $('#draw-custom-clear').addEventListener('click', clearPalette);
  $('#palette-random').addEventListener('click', randomizePalette);
  $('#palette-new').addEventListener('click', newPalette);
  $('#palette-rename').addEventListener('click', renamePalette);
  $('#palette-delete').addEventListener('click', deletePalette);
  $('#palette-set').addEventListener('change', ({ target }) => {
    active = Number(target.value);
    selectedSlot = null;
    paletteChanged();
  });
  $('#draw-pipette').addEventListener('click', () => setPicking(!picking));
  document.addEventListener('keydown', (event) => {
    if (event.key === 'Escape' && picking) setPicking(false);
  });
  $('#draw-fill').addEventListener('click', () => edit(() => frames[current].fill(color)));
  $('#draw-clear').addEventListener('click', () => edit(() => frames[current].fill(0)));
  $('#draw-undo').addEventListener('click', () => restore(undoStack, redoStack));
  $('#draw-redo').addEventListener('click', () => restore(redoStack, undoStack));

  $('#frame-add').addEventListener('click', () => edit(() => {
    frames.splice(current + 1, 0, blank());
    current++;
  }, true));
  $('#frame-copy').addEventListener('click', () => edit(() => {
    frames.splice(current + 1, 0, frames[current].slice());
    current++;
  }, true));
  $('#frame-delete').addEventListener('click', () => edit(() => {
    frames.splice(current, 1);
    current = Math.min(current, frames.length - 1);
  }, true));
  const move = (step) => edit(() => {
    const [frame] = frames.splice(current, 1);
    current += step;
    frames.splice(current, 0, frame);
  }, true);
  $('#frame-earlier').addEventListener('click', () => move(-1));
  $('#frame-later').addEventListener('click', () => move(1));

  const delayInput = $('#draw-delay');
  delayInput.value = delay;
  delayInput.addEventListener('change', () => {
    const value = Number(delayInput.value);
    if (Number.isFinite(value) && value > 0) delay = clampDelay(value);
    delayInput.value = delay;
    save();
    // restart with the new timing
    if (playing !== null) {
      stop();
      play();
    }
  });
  $('#draw-play').addEventListener('click', play);

  const nameInput = $('#draw-name');
  nameInput.value = name;
  nameInput.addEventListener('input', () => {
    name = nameInput.value;
    save();
  });
  $('#draw-upload').addEventListener('click', () => upload().catch((error) => notify(error.message, 'error')));
  $('#draw-download').addEventListener('click', () => download().catch((error) => notify(error.message, 'error')));

  document.addEventListener('keydown', (event) => {
    if ($('#panel-draw').hidden || !(event.ctrlKey || event.metaKey) || event.altKey) return;
    if (event.target.matches?.('input, textarea')) return;
    const key = event.key.toLowerCase();
    if (key === 'z' && !event.shiftKey) {
      event.preventDefault();
      restore(undoStack, redoStack);
    } else if (key === 'y' || (key === 'z' && event.shiftKey)) {
      event.preventDefault();
      restore(redoStack, undoStack);
    }
  });

  try {
    live = localStorage.getItem(LIVE_KEY) !== 'off';
  } catch {
    // storage is blocked, default to on
  }
  $('#draw-live').checked = live;
  $('#draw-live').addEventListener('change', ({ target }) => {
    setLive(target.checked);
    try {
      localStorage.setItem(LIVE_KEY, target.checked ? 'on' : 'off');
    } catch {
      // storage is blocked
    }
  });
  // the badge no longer shows the drawing
  app.smp.addEventListener('disconnect', () => { liveSent = []; });

  app.addEventListener('change', update);
  update();

  return () => {
    // the canvas had no size while the tab was hidden
    queueRender();
    // the badge may show something else by now, so send everything again
    liveSent = [];
    syncLive();
  };
}

export function leaveDraw() {
  stop();
}
