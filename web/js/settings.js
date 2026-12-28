// The Settings tab

import { app } from './app.js';
import { $, el, notify, promptDialog } from './dom.js';
import { LAYOUTS } from './firmware-file.js';
import { deviceName } from './formats.js';

const PREFIX = 'LED_BLE_';
// default names of the badges that are to keep them
const KEEP_NAME_KEY = 'cool-s-keep-name';
// has to match badge_name_valid() in the firmware
const NAME_CHARS = /^[\x20-\x21\x23-\x5b\x5d-\x7e]*$/;
// brightness of firmware without settings
const LEGACY_BRIGHTNESS = 30;

// Accelerometer settings as LIS2DW12 register values, in the order of enum accel_param in accel.h.
// Times are in samples at hz.
const ms = (samples, hz) => `${Math.round((samples / hz) * 1000)} ms`;
const ACCEL = [
  { group: 'Taps', label: 'Tap strength, left or right', min: 0, max: 31,
    text: (v) => (v ? `${Math.round(v * 62.5)} mg` : 'Off') },
  { label: 'Tap strength, top or bottom', min: 0, max: 31, text: (v) => (v ? `${Math.round(v * 62.5)} mg` : 'Off') },
  { label: 'Tap strength, front or back', min: 0, max: 31, text: (v) => (v ? `${Math.round(v * 62.5)} mg` : 'Off') },
  { label: 'Longest tap', min: 0, max: 3, text: (v, hz) => ms(v ? 8 * v : 4, hz) },
  { label: 'Quiet after a tap', min: 0, max: 3, text: (v, hz) => ms(v ? 4 * v : 2, hz) },
  { label: 'Most time between double taps', min: 0, max: 15, text: (v, hz) => ms(v ? 32 * v : 16, hz) },
  { group: 'Orientation', label: 'Tilt before another side is up', min: 0, max: 3,
    text: (v) => `${[80, 70, 60, 50][v]}°` },
  { group: 'Falls', label: 'Free fall below', min: 0, max: 7,
    text: (v) => `${[156, 219, 250, 312, 344, 406, 469, 500][v]} mg` },
  { label: 'Shortest fall', min: 0, max: 63, text: (v, hz) => ms(v, hz) },
  { group: 'Jolts, still and moving', label: 'Jolt strength', min: 1, max: 63, text: (v) => `${v * 31.25} mg` },
  { label: 'Shortest jolt', min: 0, max: 3, text: (v, hz) => (v ? ms(v, hz) : 'One sample') },
  { label: 'Still after', min: 0, max: 15,
    text: (v, hz) => (v ? `${((512 * v) / hz).toFixed(1)} s` : ms(16, hz)) },
];

// Switches by their field of settings()
const SWITCHES = {
  chaos_comm: '#settings-chaos-comm',
  receive_scripts: '#settings-receive-scripts',
  // rev2 only
  fast_charging: '#settings-fast-charging',
  charging_led: '#settings-charging-led',
};

// undefined: not read yet, null: not supported
let settings;
// [{ name, hash }] of the scripts not taken from other badges
let blocked = [];
let loading = false;

// the latest value, sent once the previous one has arrived
let brightnessWanted = null;
let brightnessSending = false;

const legacy = () => settings === null;
// whether scripts can talk to nearby badges
export const hasChaosComm = () => Boolean(settings) && 'chaos_comm' in settings;
const hasReceiveScripts = () => Boolean(settings) && 'receive_scripts' in settings;
const nameMax = () => settings?.max ?? 18;

function nameProblem(name) {
  if (name.length > nameMax()) return `At most ${nameMax()} characters.`;
  if (!NAME_CHARS.test(name)) return 'Use letters, digits, spaces and plain punctuation, without " or \\.';
  return '';
}

async function sendBrightness() {
  if (brightnessSending) return;
  brightnessSending = true;
  try {
    while (brightnessWanted !== null && app.ready) {
      const value = brightnessWanted;
      brightnessWanted = null;
      await app.badge.setBrightness(value, legacy());
      if (settings) settings.brightness = value;
    }
  } catch (error) {
    if (app.smp.connected) notify(`Could not change the brightness: ${error.message}`, 'error');
  } finally {
    brightnessSending = false;
    brightnessWanted = null;
  }
}

export async function loadSettings() {
  if (!app.smp.connected || loading) return;
  loading = true;
  try {
    settings = await app.badge.settings();
    blocked = hasReceiveScripts() ? await app.badge.blockedScripts() : [];
  } catch (error) {
    notify(`Could not read the settings: ${error.message}`, 'error');
  } finally {
    loading = false;
    show();
  }
}

export function resetSettings() {
  settings = undefined;
  blocked = [];
  show();
}

function show() {
  const known = Boolean(settings);
  const brightness = known ? settings.brightness : legacy() ? LEGACY_BRIGHTNESS : null;
  if (brightness !== null && !brightnessSending) $('#settings-brightness').value = brightness;
  $('#settings-name').value = known ? settings.name : '';
  $('#settings-name').placeholder = known ? settings.default : '';
  $('#settings-name').maxLength = nameMax();
  if (known && settings.accel) {
    ACCEL.forEach((_, i) => { $(`#settings-accel-${i}`).value = settings.accel[i] ?? ACCEL[i].min; });
  }
  for (const [field, id] of Object.entries(SWITCHES)) $(id).checked = Boolean(settings?.[field]);
  showBlocked();
  update();
}

const hex = (bytes) => Array.from(bytes, (byte) => byte.toString(16).padStart(2, '0')).join('');

function showBlocked() {
  const rows = blocked.map(({ name, hash }) => {
    const remove = el('button', { type: 'button', textContent: 'Remove', 'aria-label': `Remove ${name}` });
    remove.addEventListener('click', () => changeBlocked(() => app.badge.unblockScript(hash)));
    return el('li', {}, el('span', { className: 'blocked-name', textContent: name }),
      el('span', { className: 'blocked-hash mono', title: `SHA-256 ${hex(hash)}`, textContent: hex(hash.subarray(0, 4)) }),
      remove);
  });
  $('#settings-blocked').replaceChildren(...(rows.length ? rows : [el('li', { className: 'hint', textContent: 'None' })]));
}

async function changeBlocked(change) {
  await app.run(async () => {
    try {
      await change();
    } finally {
      // the badge may have changed it as well
      if (app.ready) blocked = await app.badge.blockedScripts();
    }
  });
  show();
}

async function blockFile(file) {
  const data = await file.arrayBuffer();
  const hash = new Uint8Array(await crypto.subtle.digest('SHA-256', data));
  await changeBlocked(() => app.badge.blockScript(deviceName(file.name, 'py'), hash));
}

const accelValues = () => Uint8Array.from(ACCEL, (_, i) => Number($(`#settings-accel-${i}`).value));

async function saveAccel(values) {
  try {
    await app.badge.setSettings({ accel: values });
    if (values.length) settings.accel = values;
    else await loadSettings();
  } catch (error) {
    if (app.smp.connected) notify(`Could not change the motion settings: ${error.message}`, 'error');
    show();
  }
}

function setupAccel() {
  const rows = [];
  ACCEL.forEach(({ group, label, min, max }, i) => {
    if (group) rows.push(el('h4', { textContent: group }));
    const input = el('input', { id: `settings-accel-${i}`, type: 'range', min, max, step: 1, value: min,
      disabled: true, autocomplete: 'off' });
    rows.push(el('label', { htmlFor: input.id, textContent: label }),
      el('div', { className: 'slider' }, input, el('output', { id: `settings-accel-${i}-value`, htmlFor: input.id })));
    input.addEventListener('input', update);
    // only when released
    input.addEventListener('change', () => saveAccel(accelValues()));
  });
  $('#settings-accel').replaceChildren(...rows);
  $('#settings-advanced-show').addEventListener('change', update);
  $('#settings-accel-reset').addEventListener('click', () => saveAccel(new Uint8Array()));
}

function update() {
  const connected = app.ready && settings !== undefined;
  const known = Boolean(settings);

  $('#settings-unsupported').hidden = !(app.ready && legacy());
  $('#settings-disconnected').hidden = app.ready;
  $('#settings-board').textContent = app.ready && app.soc ? (LAYOUTS[app.target]?.name ?? app.target) : '–';

  const slider = $('#settings-brightness');
  slider.disabled = !connected;
  $('#settings-brightness-value').textContent = connected ? `${slider.value} %` : '–';
  $('#settings-brightness-hint').textContent = legacy()
    ? 'This firmware cannot report its brightness, so the slider starts at the default.'
    : 'The badge changes right away and saves the brightness a few seconds after you stop.';

  const hasAccel = known && Boolean(settings.accel);
  $('#settings-advanced').hidden = !hasAccel;
  $('#settings-motion').hidden = !$('#settings-advanced-show').checked;
  if (hasAccel) {
    const hz = settings.accel_rate || 400;
    ACCEL.forEach(({ text }, i) => {
      const slider = $(`#settings-accel-${i}`);
      slider.disabled = !app.ready || app.busy;
      $(`#settings-accel-${i}-value`).textContent = text(Number(slider.value), hz);
    });
    $('#settings-accel-reset').disabled = !app.ready || app.busy;
  }

  $('#settings-chaos').hidden = !hasChaosComm();
  $('#settings-charging').hidden = !(known && 'fast_charging' in settings);
  for (const id of Object.values(SWITCHES)) $(id).disabled = !known || !app.ready || app.busy;
  if (known && !settings.chaos_comm) $('#settings-receive-scripts').disabled = true;
  for (const button of document.querySelectorAll('#settings-block, #settings-blocked button')) {
    button.disabled = !app.ready || app.busy;
  }

  const input = $('#settings-name');
  const name = input.value.trim();
  const problem = nameProblem(name);
  input.disabled = !known || !app.ready || app.busy;
  input.setAttribute('aria-invalid', String(Boolean(problem)));
  $('#settings-name-save').disabled = input.disabled || Boolean(problem) || name === settings?.name;
  $('#settings-name-reset').disabled = input.disabled || settings?.name === '';
  $('#settings-name-hint').textContent = problem || (known
    ? `The badge is found as ${PREFIX}${settings.name || settings.default}. ` +
      'A new name shows from the next time you connect; ' +
      'a phone or computer that knows the badge may keep showing the old name for a while.'
    : '');
  $('#settings-name-hint').classList.toggle('error', Boolean(problem));
}

async function saveName(name) {
  await app.run(async () => {
    await app.badge.setSettings({ name });
    settings.name = name;
    notify(`The badge will be called ${PREFIX}${name || settings.default} once you disconnect.`);
  });
  show();
}

function keptNames() {
  try {
    return JSON.parse(localStorage.getItem(KEEP_NAME_KEY)) ?? [];
  } catch {
    return [];
  }
}

// Offers to rename a badge that has its default name, until cancelled once.
export async function offerName() {
  if (settings?.name !== '' || keptNames().includes(settings.default)) return;
  const badge = settings.default;
  const close = () => $('#prompt').close();
  app.smp.addEventListener('disconnect', close);
  const name = await promptDialog('Name your badge',
    `It is still called ${PREFIX}${badge}. Choose what comes after ${PREFIX} instead, or cancel to keep the name. ` +
    'You can also change it later on the Settings tab.', '', 'OK', nameProblem);
  app.smp.removeEventListener('disconnect', close);
  if (!app.ready) return;
  if (name !== null) {
    await saveName(name);
    return;
  }
  try {
    localStorage.setItem(KEEP_NAME_KEY, JSON.stringify([...keptNames(), badge]));
  } catch {
    // storage is blocked
  }
}

export function setupSettings() {
  setupAccel();
  const slider = $('#settings-brightness');
  slider.addEventListener('input', () => {
    $('#settings-brightness-value').textContent = `${slider.value} %`;
    brightnessWanted = Number(slider.value);
    sendBrightness();
  });

  for (const [field, id] of Object.entries(SWITCHES)) {
    $(id).addEventListener('change', async ({ target }) => {
      const value = target.checked;
      await app.run(async () => {
        await app.badge.setSettings({ [field]: value });
        settings[field] = value;
      });
      // shows the previous value again if it failed
      show();
    });
  }

  $('#settings-block').addEventListener('click', () => $('#settings-block-file').click());
  $('#settings-block-file').addEventListener('change', ({ target }) => {
    const [file] = target.files;
    target.value = '';
    if (file) blockFile(file);
  });

  const input = $('#settings-name');
  input.addEventListener('input', update);
  $('#settings-name-form').addEventListener('submit', (event) => {
    event.preventDefault();
    const name = input.value.trim();
    if (!$('#settings-name-save').disabled) saveName(name);
  });
  $('#settings-name-reset').addEventListener('click', () => saveName(''));
  $('#settings-go-firmware').addEventListener('click', () => {
    $('#tab-firmware').click();
    $('#tab-firmware').focus();
  });

  app.addEventListener('change', update);
  show();

  // the settings may have changed since connecting
  return () => {
    if (app.ready && !app.busy) loadSettings();
  };
}
