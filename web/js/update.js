import { app } from './app.js';
import { $, el, notify, confirmDialog, touchScreen } from './dom.js';
import { readFirmware, toHex, LAYOUTS } from './firmware-file.js';
import { knownDevice } from './smp.js';
import { formatBytes } from './formats.js';

const RESTART_TIMEOUT = 180000;
const RETRY_DELAY = 3000;
// MCUboot needs a bit longer than this to swap two images
const SWAP_TIME = 30000;
// Firmware up to v0.6 often loses the link while erasing a slot. The erase continues, so reconnect and resume.
const RESUME_TIMEOUT = 90000;
const MAX_DROPS_WITHOUT_PROGRESS = 5;
// New firmware confirms itself after 30 seconds or reverts after 90.
const PROVING_TIMEOUT = 120000;
// has to match APPROVAL_TIMEOUT in update_approval.c
const APPROVAL_SECONDS = 30;

let selected = null;
let selection = 0;
// hash of the image being installed, until the result is known
let expected = null;
let updating = null;
let afterReconnect;
// firmware/manifest.json, lists the latest development build and release
let manifest = null;
let downloading = false;
// badge and version the update banner was dismissed for
let dismissed = '';
let pressTimer = null;
// resolves with the device once the firmware loader was chosen
let loaderChosen = null;

// maps badges to their firmware loaders and back, by Web Bluetooth device id
const PARTNERS_KEY = 'cool-s-loaders';

const hexHash = (image) => (image?.hash ? toHex(image.hash) : '');
// The package for a kind of firmware. Older manifests only have file, for rev1.
export const fileFor = (entry, target) =>
  entry?.files?.[target] ?? (target === 'nrf52840' ? entry?.file : null);
// rev1's large firmware replaces the two firmware slots with a firmware loader and one larger slot
const LARGE = 'nrf52840-loader';
const isSwitchToLarge = (firmware) => app.target === 'nrf52840' && firmware.target === LARGE;
// The kind of firmware this badge gets from entry. Rev1 badges move to the large firmware once it is published.
function targetFor(entry) {
  const target = app.target ?? 'nrf52840';
  return target === 'nrf52840' && entry?.files?.[LARGE] ? LARGE : target;
}
const packageFor = (entry) => fileFor(entry, targetFor(entry));
// null if there is no package for this badge
const forThisBadge = (entry) => (packageFor(entry) ? entry : null);
const activeImage = () => app.images.find((image) => image.active);
// hash of the installed firmware loader
const installedLoaderHash = () => hexHash(app.inLoader ? activeImage() : app.images.find((image) => image.slot === 1));
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

export const published = () => manifest;
export const isUpdating = () => updating !== null;
export const stopWaiting = () => updating?.abort();

// Also hides the button prompt.
function setStatus(text, { kind = '', progress } = {}) {
  clearInterval(pressTimer);
  $('#press-prompt').hidden = true;
  $('#update-status').textContent = text;
  $('#update-status').className = `status ${kind}`;
  const bar = $('#update-bar');
  bar.hidden = progress === undefined;
  if (progress === null) bar.removeAttribute('value');
  else if (progress !== undefined) bar.value = progress;
}

function askForPresses() {
  setStatus('To confirm the update, press all 4 buttons on the badge twice, the order does not matter.', { progress: null });
  const deadline = Date.now() + APPROVAL_SECONDS * 1000;
  const tick = () => {
    const left = Math.ceil((deadline - Date.now()) / 1000);
    $('#press-countdown').textContent = left > 0
      ? `${left} seconds left`
      : 'Time is up. If the badge no longer breathes yellow, start the update again.';
    if (left <= 0) clearInterval(pressTimer);
  };
  tick();
  pressTimer = setInterval(tick, 1000);
  const prompt = $('#press-prompt');
  prompt.hidden = false;
  prompt.scrollIntoView({ block: 'nearest', behavior: 'smooth' });
}

// '0.10' is newer than '0.9'
function compareVersions(a, b) {
  const pa = a.split('.').map(Number);
  const pb = b.split('.').map(Number);
  for (let i = 0; i < Math.max(pa.length, pb.length); i++) {
    const diff = (pa[i] ?? 0) - (pb[i] ?? 0);
    if (diff) return Math.sign(diff);
  }
  return 0;
}

const runningText = () => {
  if (app.inLoader) return 'This badge is in its firmware loader and waits for firmware.';
  return app.version ? `This badge runs v${app.version}.` : 'This badge runs older firmware.';
};

const formatDate = (iso) => new Date(iso).toLocaleDateString(undefined, { dateStyle: 'medium' });

export function updateRemote() {
  const release = forThisBadge(manifest?.release);
  const sameVersion = Boolean(app.ready && release && app.version === release.version);
  // the same version with two firmware slots still has to move to the large firmware
  const moveOnly = sameVersion && targetFor(release) !== app.target;
  // also allow reinstalling the same version
  const current = sameVersion && !moveOnly;
  const newer = Boolean(app.ready && release && !current &&
    (moveOnly || !app.version || compareVersions(release.version, app.version) > 0));
  const available = moveOnly
    ? `Firmware v${release.version} is available with more room for future updates.`
    : `Firmware v${release?.version} is available.`;
  $('#fw-upgrade').hidden = !release;
  if (release) {
    const running = runningText();
    let text = `The latest release is v${release.version}, released ${formatDate(release.date)}.`;
    if (current) text = `This badge runs the latest release, v${release.version}.`;
    else if (moveOnly) text = `${available} ${running}`;
    else if (newer) text = `Firmware v${release.version} is available, released ${formatDate(release.date)}. ${running}`;
    else if (app.ready) text = `The latest release is v${release.version}. ${running}`;
    $('#fw-upgrade-text').textContent = text;
    $('#fw-upgrade-install').textContent = newer ? `Upgrade to v${release.version}` : `Install v${release.version}`;
    $('#fw-upgrade-install').classList.toggle('primary', newer);
    $('#fw-upgrade-notes').href = release.url;
  }
  $('#fw-upgrade-install').disabled = !app.ready || app.busy || downloading;

  // Not shown on the Firmware Update tab, during an update or once dismissed for this version.
  const key = newer ? `${app.smp.device?.id}:${app.version}:${release.version}` : '';
  const onFirmwareTab = $('#tab-firmware').getAttribute('aria-selected') === 'true';
  $('#fw-available').hidden = !key || key === dismissed || onFirmwareTab || isUpdating();
  if (key) {
    $('#fw-available-text').textContent = `${available} ${runningText()}`;
    $('#fw-available').dataset.key = key;
  }

  const latest = forThisBadge(manifest?.latest);
  $('#fw-dev').hidden = !latest;
  if (latest) {
    const link = el('a', { href: latest.url, target: '_blank', rel: 'noopener noreferrer', className: 'mono' },
      latest.commit.slice(0, 7));
    $('#fw-dev-text').replaceChildren(
      'The newest build of the main branch, commit ', link,
      ` from ${formatDate(latest.date)}, reports itself as v${latest.version}.`,
    );
  }
  // a firmware loader keeps no previous firmware
  $('#fw-dev-fallback').hidden = app.fwLoader || targetFor(latest) === LARGE;
  $('#fw-dev-install').disabled = !app.ready || app.busy || downloading;
}

function update() {
  updateRemote();
  const active = app.ready ? activeImage() : null;
  $('#fw-version').textContent = app.ready ? (app.version ? `v${app.version}` : 'Unknown') : '–';
  $('#fw-hash').textContent = active ? hexHash(active).slice(0, 16) : '–';
  let state = '–';
  // updates through the firmware loader need no confirmation
  if (app.ready && app.inLoader) state = 'Firmware loader, waiting for firmware';
  else if (active) state = app.fwLoader ? 'Running' : active.confirmed ? 'Confirmed' : 'On trial';
  $('#fw-state').textContent = state;

  const installed = Boolean(selected && active && hexHash(active) === toHex(selected.hash));
  $('#firmware-installed').hidden = !installed;
  $('#firmware-input').disabled = app.busy || downloading;
  $('#install').disabled = !app.ready || app.busy || downloading || !selected || installed;
}

function showSelected(firmware) {
  selected = firmware;
  $('#file-fw-name').textContent = firmware.fileName;
  $('#file-fw-size').textContent = formatBytes(firmware.data.length);
  $('#file-fw-hash').textContent = toHex(firmware.hash).slice(0, 16);
  $('#firmware-summary').hidden = false;
  $('#firmware-error').hidden = true;
}

async function selectFile(file) {
  if (!file) return;
  const id = ++selection;
  selected = null;
  update();
  $('#firmware-summary').hidden = true;
  $('#firmware-error').hidden = true;
  setStatus('');

  try {
    const firmware = await readFirmware(file);
    if (id !== selection) return;
    showSelected(firmware);
  } catch (error) {
    if (id !== selection) return;
    $('#firmware-error').textContent = error.message;
    $('#firmware-error').hidden = false;
  }
  update();
}

const KEEP_NEARBY = 'This takes a few minutes. Keep the badge powered and nearby, and keep this page open.';

const SWITCH_TO_LARGE = 'This update moves the badge to a new setup with more room for firmware. ' +
  'It installs a firmware loader in place of the second firmware slot. Files and settings stay. ' +
  'Going back to the old setup needs USB recovery.';

// loaderPackage: firmware loader to install first
async function install(firmware, title = 'Update the firmware?', message = KEEP_NEARBY, loaderPackage = null) {
  if (app.ready && isSwitchToLarge(firmware)) message = `${SWITCH_TO_LARGE} ${message}`;
  const confirmed = await confirmDialog(title, message, 'Update');
  if (!confirmed) return;

  await app.run(async () => {
    expected = null;
    // losing the link is expected during the update
    updating = new AbortController();
    updateRemote();
    const { signal } = updating;
    // what goes into the second slot
    let image = firmware;
    const inOtherSlot = (other) => !other.active && hexHash(other) === toHex(image.hash);
    let uploadedNow = false;
    try {
      setStatus('Checking the badge…', { progress: null });
      await loadFirmwareState();
      const switching = isSwitchToLarge(firmware);
      // other firmware would never boot
      if (firmware.target !== app.target && !switching) {
        throw new Error(`This firmware is for ${LAYOUTS[firmware.target]?.name ?? 'another badge'}, ` +
          `but this badge needs ${LAYOUTS[app.target]?.name ?? app.target}.`);
      }
      if (app.fwLoader) {
        await installWithLoader(firmware, signal, loaderPackage);
        return;
      }
      if (activeImage()?.confirmed === false) {
        // the other slot holds the fallback until then
        const proven = await waitUntilConfirmed('Waiting for the running firmware to prove that it works…', signal);
        if (!proven) throw new Error('The running firmware is not confirmed. Restart the badge and try again.');
      }
      if (switching && !firmware.loaderHash) {
        image = loaderPackage ?? (await publishedLoader());
        if (!image) throw new Error('The large firmware needs its firmware loader. Install the -rev1-loader.bin file first.');
      }
      let images = await app.badge.images();

      if (!images.some(inOtherSlot)) {
        await uploadResumable(image, signal, switching ? 'the firmware loader' : 'firmware');
        uploadedNow = true;
        setStatus('Checking the uploaded image…', { progress: null });
        images = await app.badge.images();
      }

      const uploaded = images.find(inOtherSlot);
      if (!uploaded) throw new Error('The badge does not report the uploaded image. Please try again.');
      if (!uploaded.pending) {
        // an upload was already approved
        if (app.needsPresses && !uploadedNow) askForPresses();
        await app.badge.testImage(image.hash);
      }

      if (switching) await continueInLoader(firmware, signal);
      else await restartInto(toHex(firmware.hash), signal);
    } catch (error) {
      const reason = app.needsPresses && app.badge.isNotApproved(error)
        ? 'It was not confirmed on the badge, which needs all 4 buttons pressed twice. Start the update again.'
        : error.message;
      setStatus(`Update failed: ${reason}`, { kind: 'error' });
      // reload the media list after a reconnect
      if (app.smp.connected && !app.inLoader) await afterReconnect();
    } finally {
      updating = null;
    }
  });
}

// Restarts a rev1 badge into its new firmware loader and installs the large firmware from there.
// The badge returns to its previous firmware if that does not complete.
async function continueInLoader(firmware, signal) {
  const badge = app.smp.device;
  try {
    await app.badge.reset();
  } catch (error) {
    // the link may drop before the response arrives
    if (app.smp.connected) throw error;
  }
  app.ready = false;
  app.changed();
  setStatus('Installing the firmware loader. The badge restarts, which takes about 40 seconds…', { progress: null });
  await sleep(SWAP_TIME);
  app.smp.disconnect();
  await switchToLoader(badge, signal);

  if (firmware.loaderHash) {
    setStatus('The badge is in its firmware loader. Install the large firmware now, or it returns to its previous firmware ' +
      'after 5 minutes without a connection.', { kind: 'success' });
    return;
  }
  await uploadResumable(firmware, signal);
  await restartInto(toHex(firmware.hash), signal, badge);
}

// Restarts into the firmware loader, which replaces the firmware. The loader has its own Bluetooth
// address, so the browser sees it as another device.
// firmware can also be a loader package, which leaves the badge in the new loader.
async function installWithLoader(firmware, signal, loaderPackage) {
  let badge;
  if (app.inLoader) {
    // already in the firmware loader
    badge = await permittedDevice(partners()[app.smp.device.id]);
  } else {
    badge = app.smp.device;
    askForPresses();
    try {
      await app.badge.enterLoader();
    } catch (error) {
      // the link may drop before the response arrives
      if (app.smp.connected) throw error;
    }
    app.ready = false;
    app.changed();
    setStatus('The badge restarts into its firmware loader…', { progress: null });
    // wait for the restart
    await sleep(RETRY_DELAY);
    app.smp.disconnect();
    await switchToLoader(badge, signal);
  }

  if (firmware.loaderHash) {
    await updateLoader(firmware, signal);
    setStatus('The firmware loader is updated. The badge stays in it until it gets firmware: install that now.',
      { kind: 'success' });
    return;
  }
  if (loaderPackage && installedLoaderHash() !== toHex(loaderPackage.loaderHash)) {
    await updateLoader(loaderPackage, signal);
  }
  // the old firmware is gone until the upload completes
  await uploadResumable(firmware, signal);
  await restartInto(toHex(firmware.hash), signal, badge);
}

function partners() {
  try {
    return JSON.parse(localStorage.getItem(PARTNERS_KEY)) ?? {};
  } catch {
    return {};
  }
}

function rememberPartners(badge, loader) {
  const known = partners();
  known[badge.id] = loader.id;
  known[loader.id] = badge.id;
  try {
    localStorage.setItem(PARTNERS_KEY, JSON.stringify(known));
  } catch {
    // storage is blocked
  }
}

// A previously allowed device, null if unknown.
async function permittedDevice(id) {
  if (!id || !navigator.bluetooth?.getDevices) return null;
  try {
    return (await navigator.bluetooth.getDevices()).find((device) => device.id === id) ?? null;
  } catch {
    return null;
  }
}

// Finds the badge's firmware loader, or asks for it.
async function switchToLoader(badge, signal) {
  let loader = null;
  const known = partners()[badge.id];
  if (known) {
    const deadline = Date.now() + RESTART_TIMEOUT;
    while (!loader && !signal.aborted && Date.now() < deadline) {
      loader = await knownDevice(known);
      if (!loader) await sleep(RETRY_DELAY);
    }
  }
  loader ??= await askForLoader(signal);
  rememberPartners(badge, loader);
  app.smp.use(loader);
  if (!(await reconnect(signal, RESTART_TIMEOUT)) || !app.inLoader) {
    throw new Error('Could not connect to the firmware loader. Press Connect, choose LED_BLE_UPDATE and install again.');
  }
}

// The device picker needs a click, so wait for the prompt's button.
function askForLoader(signal) {
  setStatus('Waiting for the firmware loader to be chosen…', { progress: null });
  const prompt = $('#loader-prompt');
  prompt.hidden = false;
  prompt.scrollIntoView({ block: 'nearest', behavior: 'smooth' });
  return new Promise((resolve, reject) => {
    loaderChosen = resolve;
    signal.addEventListener('abort', () => reject(new Error('Stopped waiting for the firmware loader.')), { once: true });
  }).finally(() => {
    loaderChosen = null;
    prompt.hidden = true;
  });
}

// Installs a new firmware loader and restarts into it.
async function updateLoader(pkg, signal) {
  await uploadResumable(pkg, signal, 'the firmware loader');
  try {
    await app.badge.reset();
  } catch (error) {
    if (app.smp.connected) throw error;
  }
  app.ready = false;
  app.changed();
  setStatus('Installing the new firmware loader. The badge restarts…', { progress: null });
  await sleep(RETRY_DELAY);
  app.smp.disconnect();
  // the address stays the same
  if (!(await reconnect(signal, RESTART_TIMEOUT)) || !app.inLoader) {
    const buttons = app.target === LARGE ? 'its bottom two buttons' : 'the Boot button on its back';
    throw new Error(`The badge did not come back in its firmware loader. Hold ${buttons} while it ` +
      'restarts, then press Connect and choose LED_BLE_UPDATE.');
  }
  if (installedLoaderHash() !== toHex(pkg.loaderHash)) throw new Error('The firmware loader was not replaced. Try again.');
}

async function reconnect(signal, timeout) {
  const deadline = Date.now() + timeout;
  while (!signal.aborted && Date.now() < deadline) {
    await sleep(RETRY_DELAY);
    if (signal.aborted) break;
    try {
      await app.smp.connect();
      await loadFirmwareState();
    } catch {
      app.smp.disconnect();
      continue;
    }
    app.ready = true;
    app.changed();
    return true;
  }
  return false;
}

async function uploadResumable(firmware, signal, what = 'firmware') {
  let furthest = 0;
  let drops = 0;
  const onProgress = (value) => {
    if (value > furthest) {
      furthest = value;
      drops = 0;
    }
    setStatus(`Uploading ${what}… ${Math.floor(value * 100)}%`, { progress: value });
  };

  for (;;) {
    if (furthest === 0) {
      if (app.needsPresses) askForPresses();
      else setStatus('Preparing flash. This can take up to a minute…', { progress: null });
    }
    try {
      await app.badge.uploadImage(firmware.data, firmware.sha, onProgress);
      return;
    } catch (error) {
      // if still connected the badge refused, so retrying does not help
      if (app.smp.connected || ++drops > MAX_DROPS_WITHOUT_PROGRESS) throw error;
    }
    setStatus('The connection dropped. Reconnecting to resume the upload…', { progress: null });
    if (!(await reconnect(signal, RESUME_TIMEOUT))) {
      throw new Error('Could not reconnect. Press Connect, then Update firmware to resume.');
    }
  }
}

// next: the device to connect to after leaving the firmware loader, null if unknown
async function restartInto(target, signal, next) {
  try {
    await app.badge.reset();
  } catch (error) {
    // the link may drop before the response arrives
    if (app.smp.connected) throw error;
  }
  expected = target;
  app.ready = false;
  app.changed();
  setStatus('Installing. The badge restarts, which takes 30 to 60 seconds…', { progress: null });

  // wait for the restart, to not reconnect to the old firmware
  await sleep(RETRY_DELAY);
  app.smp.disconnect();

  if (next === null) {
    setStatus('Installed. The badge restarts with the new firmware: press Connect and choose it to check.',
      { kind: 'success' });
    expected = null;
    return;
  }
  if (next) app.smp.use(next);
  if (await reconnect(signal, RESTART_TIMEOUT)) {
    await checkUpdateResult(signal);
    if (app.smp.connected && !app.inLoader) await afterReconnect();
  } else {
    setStatus('Not reconnected. Once the badge is back, press Connect to check the update.', { kind: 'error' });
  }
}

// Waits for the firmware to confirm itself. Never confirm it from here, or a broken image would be kept.
// signal is only given during an update.
async function waitUntilConfirmed(text, signal) {
  const start = hexHash(activeImage());
  const deadline = Date.now() + PROVING_TIMEOUT;
  while (Date.now() < deadline) {
    const active = activeImage();
    if (hexHash(active) !== start) return false;
    if (active?.confirmed) return true;

    setStatus(text, { progress: null });
    await sleep(RETRY_DELAY);
    try {
      await loadFirmwareState();
      app.changed();
    } catch (error) {
      if (app.smp.connected || !signal) throw error;
      if (!(await reconnect(signal, RESTART_TIMEOUT))) throw error;
    }
  }
  return false;
}

export async function downloadFirmware(file) {
  const response = await fetch(file, { cache: 'no-cache' });
  if (!response.ok) throw new Error(`The download failed (HTTP ${response.status}).`);
  return readFirmware(new File([await response.blob()], file.split('/').pop()));
}

// The published firmware loader for rev1's large firmware, null if there is none.
async function publishedLoader() {
  const file = manifest?.release?.loaders?.[LARGE] ?? manifest?.latest?.loaders?.[LARGE];
  return file ? downloadFirmware(file) : null;
}

// Downloads and installs a package published with the site.
async function installPublished(entry, title, message) {
  const file = packageFor(entry);
  if (!file) return;
  ++selection;
  downloading = true;
  update();
  let firmware;
  try {
    setStatus('Downloading the firmware…', { progress: null });
    firmware = await downloadFirmware(file);
    setStatus('');
  } catch (error) {
    setStatus(`Could not get the firmware: ${error.message}`, { kind: 'error' });
    return;
  } finally {
    downloading = false;
    update();
  }

  let loaderPackage = null;
  const loaderFile = app.fwLoader ? entry.loaders?.[app.target] : null;
  if (loaderFile) {
    try {
      const pkg = await downloadFirmware(loaderFile);
      if (pkg.loaderHash && toHex(pkg.loaderHash) !== installedLoaderHash()) loaderPackage = pkg;
    } catch (error) {
      // continue with the installed firmware loader
      notify(`Could not get the new firmware loader: ${error.message}`, 'error');
    }
  }

  showSelected(firmware);
  update();
  const active = activeImage();
  if (!loaderPackage && active && hexHash(active) === toHex(firmware.hash)) return;
  await install(firmware, title, message, loaderPackage);
}

async function loadManifest() {
  try {
    const response = await fetch('firmware/manifest.json', { cache: 'no-cache' });
    if (!response.ok) return;
    manifest = await response.json();
  } catch {
    // opened locally or offline
    return;
  }
  update();
}

export async function loadFirmwareState() {
  app.images = await app.badge.images();
  Object.assign(app, await app.badge.firmwareInfo(app.images));
}

export async function checkUpdateResult(signal) {
  if (!expected) return;

  if (app.fwLoader) {
    if (app.inLoader) {
      setStatus('The badge is still in its firmware loader: the new firmware did not start. Install it again.', { kind: 'error' });
    } else if (hexHash(activeImage()) === expected) {
      setStatus('Update complete. The badge is running the new firmware.', { kind: 'success' });
      notify('Firmware updated.', 'success');
    } else {
      setStatus('The badge is not running the new firmware. Install it again.', { kind: 'error' });
    }
    expected = null;
    app.changed();
    return;
  }

  if (hexHash(activeImage()) === expected) {
    await waitUntilConfirmed('The new firmware is running. Waiting for it to prove that it works…', signal);
  }
  const active = activeImage();

  if (hexHash(active) === expected) {
    if (!active.confirmed) {
      setStatus(
        'The new firmware runs but has not confirmed itself. The badge returns to the previous one when it restarts.',
        { kind: 'error' },
      );
      expected = null;
      app.changed();
      return;
    }
    setStatus('Update complete. The badge is running the new firmware.', { kind: 'success' });
    notify('Firmware updated.', 'success');
  } else if (app.images.some((image) => image.pending && hexHash(image) === expected)) {
    setStatus('The update is ready but the badge has not restarted. Turn it off and on again.', { kind: 'error' });
  } else {
    setStatus(
      'The badge is still running its previous firmware. The new image was rejected or failed to start.',
      { kind: 'error' },
    );
  }
  expected = null;
  app.changed();
}

export function setupUpdate(onReconnect) {
  afterReconnect = onReconnect;

  if (touchScreen) $('#firmware-drop-text').textContent = 'Tap to choose the firmware file';
  const input = $('#firmware-input');
  input.addEventListener('change', () => {
    selectFile(input.files[0]);
    input.value = '';
  });

  const zone = $('#firmware-drop');
  zone.addEventListener('dragover', (event) => {
    event.preventDefault();
    if (!input.disabled) zone.classList.add('over');
  });
  zone.addEventListener('dragleave', () => zone.classList.remove('over'));
  zone.addEventListener('drop', (event) => {
    event.preventDefault();
    zone.classList.remove('over');
    if (!input.disabled) selectFile(event.dataTransfer.files[0]);
  });

  $('#install').addEventListener('click', () => install(selected));
  // the device picker has to be opened directly from the click
  $('#loader-choose').addEventListener('click', async () => {
    try {
      const device = await app.smp.chooseLoader();
      loaderChosen?.(device);
    } catch (error) {
      // also thrown when closing the picker
      if (error?.name !== 'NotFoundError') notify(`Could not open the Bluetooth device picker: ${error.message}`, 'error');
    }
  });
  $('#fw-upgrade-install').addEventListener('click', () => {
    const { release } = manifest;
    installPublished(release, `Install firmware v${release.version}?`, KEEP_NEARBY);
  });
  const devMessage = ({ commit }) =>
    `This installs commit ${commit.slice(0, 7)}, a development build that has not been tested like a release. ${KEEP_NEARBY}`;
  $('#fw-dev-install').addEventListener('click', () => {
    const { latest } = manifest;
    installPublished(latest, 'Flash the latest commit?', devMessage(latest));
  });
  app.addEventListener('change', update);
  $('#fw-available-show').addEventListener('click', () => {
    $('#tab-firmware').click();
    const install = $('#fw-upgrade-install');
    install.scrollIntoView({ block: 'nearest' });
    if (!install.disabled) install.click();
  });
  $('#fw-available-dismiss').addEventListener('click', () => {
    dismissed = $('#fw-available').dataset.key;
    updateRemote();
  });
  update();
  loadManifest();
}
