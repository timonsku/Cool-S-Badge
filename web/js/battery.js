// Battery display next to the badge's name

import { app } from './app.js';

// the badge measures every 30 seconds
const POLL_MS = 30000;

let timer = null;
let reading = false;

function show(battery) {
  let text = '';
  let level = '';
  let title = '';
  // rev1 only has a percentage while on battery
  if (battery?.percent !== undefined) {
    text = `${battery.percent} %`;
    level = battery.percent >= 60 ? 'good' : battery.percent >= 30 ? 'low' : 'empty';
    title = `Battery about ${battery.percent} % (${(battery.mv / 1000).toFixed(2)} V)`;
    if (battery.usb) {
      text += battery.charging ? ' ⚡' : '';
      title += battery.charging ? ', charging over USB' : ', on USB power';
    }
  } else if (battery?.usb) {
    text = 'USB';
    title = 'On USB power, charging. The badge can read its battery once it is unplugged.';
  }
  for (const badge of document.querySelectorAll('.battery')) {
    badge.hidden = !text;
    badge.textContent = text;
    badge.title = title;
    badge.className = `battery ${level}`.trim();
    badge.setAttribute('aria-label', title || text);
  }
}

async function read() {
  // do not interfere with updates and backups
  if (reading || !app.ready || app.busy) return;
  reading = true;
  try {
    const battery = await app.badge.battery();
    // not supported by the firmware
    if (battery === null) stopBattery();
    if (app.ready) show(battery);
  } catch {
    // ignore, the next reading comes soon
  } finally {
    reading = false;
  }
}

function stopBattery() {
  clearInterval(timer);
  timer = null;
  show(null);
}

export function setupBattery() {
  let wasReady = false;
  app.addEventListener('change', () => {
    if (app.ready === wasReady) return;
    wasReady = app.ready;
    stopBattery();
    if (app.ready) {
      timer = setInterval(read, POLL_MS);
      // after connecting has finished
      setTimeout(read);
    }
  });
}
