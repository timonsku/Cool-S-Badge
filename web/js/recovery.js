// The Recovery tab, which shows the badge's USB log and reinstalls firmware through MCUboot's serial recovery.

import { $, el, notify, confirmDialog } from './dom.js';
import { readFirmware, toHex, LAYOUTS } from './firmware-file.js';
import { LogView } from './log-view.js';
import { SerialClient } from './serial.js';
import { SmpError, WRITE } from './smp.js';
import { published, fileFor, downloadFirmware } from './update.js';

const PROBE_ATTEMPTS = 3;
const PROBE_TIMEOUT = 3000;
// fits MCUboot's receive buffer of 1024 bytes as base64
const CHUNK = 512;
const CHUNK_TIMEOUT = 5000;
// bootloaders that erase the whole slot first need this long
const FIRST_CHUNK_TIMEOUT = 20000;
const CHECK_TIMEOUT = 15000;
const MAX_STALLS = 5;
const LARGE = 'nrf52840-loader';

const serial = new SerialClient();
let log = null;
// null: not known, 'probing', 'recovery', 'firmware', 'silent'
let mode = null;
let soc = null;
let installing = false;
// the badge was restarted and has not come back yet, 'installed' or 'left'
let restarted = null;
let picked = null;
let selection = 0;

function setStatus(text, { kind = '', progress } = {}) {
  $('#recovery-status').textContent = text;
  $('#recovery-status').className = `status ${kind}`;
  const bar = $('#recovery-bar');
  bar.hidden = progress === undefined;
  if (progress === null) bar.removeAttribute('value');
  else if (progress !== undefined) bar.value = progress;
}

function connectionText() {
  if (serial.waiting) {
    return 'The badge is gone from USB. This page connects again once it is back. ' +
      'If that does not happen, press Connect over USB and choose it again.';
  }
  if (!serial.connected) return 'Not connected over USB.';
  if (mode === 'recovery') return `Connected, the badge is in USB recovery. It is a ${LAYOUTS[soc].name}.`;
  if (mode === 'firmware') return 'Connected, the badge is running its firmware.';
  if (mode === 'silent') return 'Connected, but the badge does not answer. Its log is still shown if it prints one.';
  return 'Connected, checking what the badge is running…';
}

function update() {
  const supported = Boolean(navigator.serial);
  $('#serial-unsupported').hidden = supported;
  $('#serial-connect').hidden = serial.connected;
  $('#serial-connect').disabled = !supported;
  $('#serial-disconnect').hidden = !serial.connected && !serial.waiting;
  $('#serial-disconnect').textContent = serial.connected ? 'Disconnect' : 'Stop waiting';
  $('#serial-disconnect').disabled = installing;
  $('#serial-status').textContent = supported ? connectionText() : '';
  $('#serial-clear').disabled = !log.text;
  $('#serial-download').disabled = !log.text;

  const ready = mode === 'recovery';
  const fromFile = $('#recovery-source').value === 'file';
  $('#recovery-needed').hidden = ready || installing;
  $('#recovery-choice').hidden = !ready;
  $('#recovery-source').disabled = installing;
  $('#recovery-file-row').hidden = !fromFile;
  $('#recovery-file').disabled = installing;
  $('#recovery-install').disabled = !ready || installing || (fromFile && !picked);
  $('#recovery-leave').disabled = !ready || installing;
  $('#recovery-large').hidden = soc !== 'nrf52840';
}

// Finds out whether the bootloader or the firmware answers. Only the firmware reports splitStatus.
async function probe() {
  mode = 'probing';
  update();
  for (let attempt = 0; attempt < PROBE_ATTEMPTS && serial.connected; attempt++) {
    try {
      const state = await serial.images(PROBE_TIMEOUT);
      mode = 'splitStatus' in state || state.images?.some((image) => 'active' in image) ? 'firmware' : 'recovery';
      break;
    } catch (error) {
      // an answer, but not one that tells
      if (error instanceof SmpError) break;
    }
  }
  if (!serial.connected) return;
  if (mode === 'probing') mode = 'silent';
  if (mode === 'recovery') {
    soc = serial.recoverySoc;
    log.mark('USB recovery, which prints no log');
    listSources();
  }
  if (restarted && mode !== 'silent') {
    const installed = restarted === 'installed';
    restarted = null;
    if (mode === 'firmware') {
      setStatus(installed ? 'Done. The badge is running its firmware again.' : 'The badge left USB recovery and is running its firmware.',
        { kind: 'success' });
    } else {
      setStatus(`${installed ? 'The firmware is installed, but the badge' : 'The badge'} is in USB recovery again. ` +
        'Let go of its buttons and restart it.', { kind: 'error' });
    }
  } else if (mode === 'recovery') {
    setStatus('');
  }
  update();
}

function listSources() {
  const { release, latest } = published() ?? {};
  const options = [];
  const add = (file, textContent) => {
    if (file) options.push(el('option', { value: file, textContent }));
  };
  add(fileFor(release, soc), `Release v${release?.version}`);
  add(fileFor(latest, soc), `Development build ${latest?.commit.slice(0, 7)}, not tested like a release`);
  if (soc === 'nrf52840') add((release?.loaders ?? {})[LARGE] ?? latest?.loaders?.[LARGE], 'Firmware loader for the large firmware');
  options.push(el('option', { value: 'file', textContent: 'A file from this computer' }));
  const select = $('#recovery-source');
  const before = select.value;
  select.replaceChildren(...options);
  if (options.some((option) => option.value === before)) select.value = before;
}

function checkTarget(firmware) {
  if (LAYOUTS[firmware.target].soc !== soc) {
    throw new Error(`This firmware is for ${LAYOUTS[firmware.target].name}, but this badge is ${LAYOUTS[soc].name}.`);
  }
  if (firmware.target === LARGE && !firmware.loaderHash) {
    throw new Error('The large firmware does not fit through USB recovery. Install its firmware loader here, ' +
      'then the large firmware on the Firmware Update tab.');
  }
}

async function pickFile(file) {
  if (!file) return;
  const id = ++selection;
  picked = null;
  $('#recovery-error').hidden = true;
  update();
  try {
    const firmware = await readFirmware(file);
    checkTarget(firmware);
    if (id === selection) picked = firmware;
  } catch (error) {
    if (id !== selection) return;
    $('#recovery-error').textContent = error.message;
    $('#recovery-error').hidden = false;
  }
  update();
}

async function upload(data) {
  let offset = 0;
  let stalls = 0;
  setStatus('Preparing flash…', { progress: null });
  while (offset < data.length) {
    const payload = { off: offset, data: data.subarray(offset, offset + CHUNK) };
    // image 0 is the firmware slot on both revisions
    if (offset === 0) Object.assign(payload, { image: 0, len: data.length });
    let next = offset;
    try {
      const answer = await serial.request(WRITE, 1, 1, payload, offset ? CHUNK_TIMEOUT : FIRST_CHUNK_TIMEOUT);
      // the bootloader names the offset it expects, also after a lost answer
      if (!Number.isInteger(answer.off)) throw new Error('The badge sent a malformed response.');
      next = answer.off;
    } catch (error) {
      if (error.name !== 'TimeoutError' || !serial.connected) throw error;
    }
    if (next > offset) stalls = 0;
    else if (++stalls > MAX_STALLS) throw new Error('The badge stopped taking data.');
    offset = next;
    setStatus(`Installing… ${Math.floor(offset / data.length * 100)}%`, { progress: offset / data.length });
  }
}

// The bootloader only lists images that it would start.
async function checkInstalled(firmware) {
  setStatus('Checking the installed firmware…', { progress: null });
  const { images } = await serial.images(CHECK_TIMEOUT);
  const installed = images?.find((image) => image.slot === 0);
  // not every bootloader sends the hash
  if (!installed || (installed.hash && toHex(installed.hash) !== toHex(firmware.hash))) {
    throw new Error('The badge does not accept the installed firmware.');
  }
}

async function install() {
  const source = $('#recovery-source').value;
  const name = $('#recovery-source').selectedOptions[0].textContent;
  const confirmed = await confirmDialog('Reinstall the firmware?',
    `This replaces the firmware on the badge with "${source === 'file' ? picked.fileName : name}". Files and settings stay. ` +
    'Keep the badge plugged in until it is done.', 'Reinstall');
  if (!confirmed || mode !== 'recovery' || installing) return;

  installing = true;
  update();
  try {
    let firmware = picked;
    if (source !== 'file') {
      setStatus('Downloading the firmware…', { progress: null });
      firmware = await downloadFirmware(source);
    }
    checkTarget(firmware);
    log.mark(`installing ${firmware.fileName}`);
    await upload(firmware.data);
    await checkInstalled(firmware);
    log.mark('installed, restarting the badge');
    try {
      await serial.request(WRITE, 0, 5);
    } catch (error) {
      // the port may close before the answer arrives
      if (serial.connected) throw error;
    }
    if (firmware.loaderHash) {
      // the firmware loader has no USB port
      await serial.disconnect();
      setStatus('The firmware loader is installed. Now press Connect at the top, choose LED_BLE_UPDATE and install the ' +
        'firmware on the Firmware Update tab.', { kind: 'success' });
    } else {
      restarted = 'installed';
      setStatus('Installed. The badge restarts with its new firmware…', { kind: 'success' });
    }
  } catch (error) {
    log.mark('reinstalling failed');
    setStatus(`Reinstalling failed. ${error.message} The badge can still enter USB recovery, so you can try again.`, { kind: 'error' });
  } finally {
    installing = false;
    update();
  }
}

// Restarts into the installed firmware.
async function leave() {
  if (mode !== 'recovery' || installing) return;
  installing = true;
  update();
  try {
    log.mark('leaving USB recovery');
    try {
      await serial.request(WRITE, 0, 5);
    } catch (error) {
      // the port may close before the answer arrives
      if (serial.connected) throw error;
    }
    restarted = 'left';
    setStatus('The badge restarts. Without working firmware, rev2 starts its Bluetooth firmware loader instead.');
  } catch (error) {
    setStatus(`Could not leave USB recovery. ${error.message}`, { kind: 'error' });
  } finally {
    installing = false;
    update();
  }
}

async function connect() {
  try {
    await serial.choose();
  } catch (error) {
    // also thrown when closing the port picker
    if (error.name === 'NotFoundError') return;
    notify(error.name === 'NetworkError' || error.name === 'InvalidStateError'
      ? 'Could not open the serial port. Close other programs that use it, such as a serial terminal, and try again.'
      : `Could not open the serial port: ${error.message}`, 'error');
  }
}

export function setupRecovery() {
  log = new LogView('cool-s-usb-log', [{ pre: $('#serial-output') }], update);
  let wasConnected = false;
  serial.addEventListener('text', ({ detail }) => log.append(detail));
  serial.addEventListener('change', () => {
    if (serial.connected !== wasConnected) {
      wasConnected = serial.connected;
      log.mark(wasConnected ? 'connected' : 'disconnected');
      mode = null;
      if (wasConnected) probe();
    }
    update();
  });

  $('#serial-connect').addEventListener('click', connect);
  $('#serial-disconnect').addEventListener('click', () => serial.disconnect());
  $('#serial-clear').addEventListener('click', () => log.clear());
  $('#serial-download').addEventListener('click', () => log.download());
  $('#recovery-source').addEventListener('change', update);
  $('#recovery-file').addEventListener('change', ({ target }) => pickFile(target.files[0]));
  $('#recovery-install').addEventListener('click', install);
  $('#recovery-leave').addEventListener('click', leave);
  window.addEventListener('beforeunload', (event) => {
    if (installing) event.preventDefault();
  });
  update();

  // called when the tab is shown
  return () => log.show();
}
