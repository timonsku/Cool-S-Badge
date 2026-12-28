import { app } from './app.js';
import { $, el, notify, setupTabs } from './dom.js';
import { setupUsage } from './usage.js';
import { setupMedia, refreshMedia, resetMedia } from './media.js';
import { setupDraw, leaveDraw } from './draw.js';
import { setupCode } from './code.js';
import { setupSettings, loadSettings, resetSettings, offerName } from './settings.js';
import { setupBattery } from './battery.js';
import { setupConsole, connectConsole } from './console.js';
import { setupRecovery } from './recovery.js';
import { setupUpdate, isUpdating, stopWaiting, loadFirmwareState, checkUpdateResult, updateRemote } from './update.js';

let connecting = false;
let disconnecting = false;

async function loadMedia() {
  try {
    await refreshMedia();
  } catch (error) {
    // still allow a firmware update
    notify(`Could not read the media storage: ${error.message}`, 'error');
  }
}

const updateMedia = setupMedia();
const showDraw = setupDraw();
const showCode = setupCode();
const showSettings = setupSettings();
setupBattery();
const showConsole = setupConsole();
const showRecovery = setupRecovery();
// reconnected after an update
setupUpdate(async () => {
  await loadMedia();
  await loadSettings();
  await connectConsole();
});

const selectMainTab = setupTabs($('#main-tabs'), (tab) => {
  $('#main-tabs-menu').value = tab.id;
  if (tab.id === 'tab-media') updateMedia();
  // start polling once the previews have stopped
  else {
    app.stopBackground().then(() => {
      if (tab.id === 'tab-code') showCode();
      if (tab.id === 'tab-settings') showSettings();
      if (tab.id === 'tab-console') showConsole();
      if (tab.id === 'tab-recovery') showRecovery();
    });
  }
  if (tab.id === 'tab-draw') showDraw();
  else leaveDraw();
  updateOffline();
  updateRemote();
});
// Replaces the tabs with a menu if they do not fit. They stay in the layout to keep measuring them.
function setupTabsMenu(tablist, menu) {
  for (const tab of tablist.querySelectorAll('[role="tab"]')) {
    menu.append(el('option', { value: tab.id, textContent: tab.textContent }));
    if (tab.getAttribute('aria-selected') === 'true') menu.value = tab.id;
  }
  menu.addEventListener('change', () => selectMainTab(document.getElementById(menu.value)));

  const fit = () => {
    const narrow = tablist.scrollWidth > tablist.clientWidth + 1;
    tablist.classList.toggle('collapsed', narrow);
    tablist.inert = narrow;
    menu.hidden = !narrow;
  };
  new ResizeObserver(fit).observe(tablist);
}
setupTabsMenu($('#main-tabs'), $('#main-tabs-menu'));
setupUsage(selectMainTab);

$('#go-firmware').addEventListener('click', () => {
  selectMainTab($('#tab-firmware'));
  $('#tab-firmware').focus();
});

// Connect was pressed, so do not reconnect automatically
let chosen = false;

async function connect() {
  chosen = true;
  try {
    await app.smp.choose();
  } catch (error) {
    // also thrown when closing the device picker
    if (error?.name === 'NotFoundError') return;
    // Bluefy can reject with a plain value
    const reason = error?.message || (typeof error === 'string' ? error : JSON.stringify(error));
    notify(`Could not open the Bluetooth device picker: ${reason ?? 'no reason given'}`, 'error');
    return;
  }
  await open();
}

// Reconnects after a page reload, silent if the badge is not in range.
let looking = false;

async function reconnectRemembered() {
  looking = true;
  app.changed();
  const device = await app.smp.remembered();
  looking = false;
  app.changed();
  // connected manually meanwhile
  if (!device || chosen || app.ready || app.busy) return;
  app.smp.use(device);
  await open();
}

async function open() {
  await app.run(async () => {
    connecting = true;
    app.changed();
    try {
      resetMedia();
      resetSettings();
      await app.smp.connect();
      await loadFirmwareState();
      // the firmware loader only supports updates
      if (!app.inLoader) {
        await loadMedia();
        await loadSettings();
        await connectConsole();
      }
      if (!app.smp.connected) return;
      app.ready = true;
      app.smp.remember(true);
      if (app.inLoader) {
        selectMainTab($('#tab-firmware'));
        notify('The badge is in its firmware loader and waits for firmware. Install it on the Firmware Update tab.');
      }
      await checkUpdateResult();
    } catch (error) {
      app.smp.disconnect();
      throw error;
    } finally {
      connecting = false;
    }
  });
  if (app.ready && !app.inLoader) await offerName();
}

const onConnectClick = () => {
  if (isUpdating()) {
    stopWaiting();
  } else if (app.ready) {
    disconnecting = true;
    // do not reconnect after a reload
    app.smp.remember(false);
    app.smp.disconnect();
    disconnecting = false;
  } else {
    connect();
  }
};
for (const button of document.querySelectorAll('.connect-button')) button.addEventListener('click', onConnectClick);

const topbar = $('#topbar');
new IntersectionObserver(([entry]) => {
  const shown = !entry.isIntersecting && entry.boundingClientRect.top < 0;
  topbar.classList.toggle('shown', shown);
  topbar.inert = !shown;
}).observe($('#connection'));

app.smp.addEventListener('disconnect', () => {
  if (!disconnecting && !connecting && !app.restarting && !isUpdating()) notify('The badge disconnected.', 'error');
  resetMedia();
  resetSettings();
});

app.addEventListener('change', () => {
  const reconnecting = isUpdating() && !app.ready;
  let label = 'Not connected';
  if (connecting && !app.ready) label = 'Connecting…';
  else if (looking && !app.ready) label = 'Looking for the badge…';
  else if (reconnecting) label = 'Reconnecting…';
  else if (app.ready) label = app.smp.device.name ?? 'Connected';

  $('#connection-label').textContent = label;
  for (const other of document.querySelectorAll('.connection-label')) other.textContent = label;
  for (const box of document.querySelectorAll('.connection')) box.classList.toggle('online', app.ready);

  for (const button of document.querySelectorAll('.connect-button')) {
    button.textContent = reconnecting ? 'Stop waiting' : app.ready ? 'Disconnect' : 'Connect';
    button.disabled = !navigator.bluetooth || (app.busy && !reconnecting);
  }
  updateOffline();
});

// The banner shown while no badge is connected. It can be dismissed on tabs that also work without one.
const OFFLINE_OPTIONAL = new Set(['tab-draw', 'tab-code']);
// never covered, the Recovery tab uses USB
const OFFLINE_NEVER = new Set(['tab-usage', 'tab-recovery']);
const putAside = new Set();
const currentTab = () => $('#main-tabs [aria-selected="true"]')?.id;

function updateOffline() {
  const tab = currentTab();
  const shown = !app.ready && !isUpdating() && !putAside.has(tab) && !OFFLINE_NEVER.has(tab);
  $('#offline').hidden = !shown;
  for (const panel of document.querySelectorAll('#panels > section')) panel.inert = shown;
  $('#offline-dismiss').hidden = !OFFLINE_OPTIONAL.has(tab);
  $('#offline-text').textContent = !navigator.bluetooth
    ? 'This browser cannot connect to the badge, see above.'
    : tab === 'tab-draw'
      ? 'Connect your badge to see the drawing on it and upload it. You can also draw without one and download it.'
      : tab === 'tab-code'
        ? 'Connect your badge to run scripts on it. You can also write one without it and download it.'
        : 'Connect your badge to use this. Until then nothing here reaches it.';
}

$('#offline-dismiss').addEventListener('click', () => {
  putAside.add(currentTab());
  updateOffline();
});

window.addEventListener('beforeunload', (event) => {
  if (app.busy) event.preventDefault();
});
// prevent files dropped beside a drop zone from replacing the page
for (const type of ['dragover', 'drop']) {
  window.addEventListener(type, (event) => event.preventDefault());
}

const BLUEFY_URL = 'https://apps.apple.com/app/bluefy-web-ble-browser/id1492822055';
// iPhones, and iPads in mobile mode
const iOS = /iPad|iPhone|iPod/.test(navigator.userAgent);
const macOrIPad = !iOS && /Macintosh/.test(navigator.userAgent);

// Suggests Bluefy on iOS, as Safari has no Web Bluetooth.
function suggestBluefy(maybeMac) {
  const copy = el('button', { type: 'button', className: 'link', textContent: 'copy the address of this page' });
  copy.addEventListener('click', async () => {
    try {
      await navigator.clipboard.writeText(location.href);
      notify('Copied. Paste it into Bluefy\'s address bar.', 'success');
    } catch {
      notify(`Open ${location.href} in Bluefy.`);
    }
  });
  const warning = $('#browser-warning');
  const store = el('a', {
    href: BLUEFY_URL, target: '_blank', rel: 'noopener noreferrer', textContent: 'Bluefy browser from the App Store',
  });
  warning.replaceChildren(...(maybeMac
    ? ['This browser has no Web Bluetooth. On a Mac, use Chrome or Edge. On an iPad, install the free ', store,
      ', then ', copy, ' and open it there.']
    : ['Safari and the other browsers on iPhone and iPad cannot use Bluetooth. Install the free ', store,
      ', then ', copy, ' and open it there.']));
  warning.hidden = false;
}

async function checkBrowser() {
  let problem = '';
  if ((iOS || macOrIPad) && window.isSecureContext && !navigator.bluetooth) {
    suggestBluefy(macOrIPad);
    return;
  }
  if (!window.isSecureContext) {
    problem = 'Bluetooth needs a secure page. Open this site over HTTPS or from localhost.';
  } else if (!navigator.bluetooth) {
    // index.html shows the warning
    return;
  } else if ((await navigator.bluetooth.getAvailability?.()) === false) {
    problem = 'Bluetooth is switched off or not available on this device.';
  }
  $('#browser-warning').hidden = !problem;
  $('#browser-warning').textContent = problem;
}

app.changed();
checkBrowser();
reconnectRemembered();

// Makes the page installable and work offline.
async function registerWorker() {
  if (!('serviceWorker' in navigator) || !window.isSecureContext) return;
  try {
    const registration = await navigator.serviceWorker.register('sw.js');
    await navigator.serviceWorker.ready;
    const urls = [location.href, ...performance.getEntriesByType('resource').map((entry) => entry.name)];
    (registration.active ?? navigator.serviceWorker.controller)?.postMessage({ type: 'cache', urls });
  } catch (error) {
    console.warn('No offline copy:', error);
  }
}
registerWorker();
