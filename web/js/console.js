// The badge's console output over the Nordic UART Service.

import { app } from './app.js';
import { $, notify } from './dom.js';
import { LogView } from './log-view.js';
import { NUS_SERVICE } from './smp.js';

const NUS_TX = '6e400003-b5a3-f393-e0a9-e50e24dcca9e';
// the Code tab only shows the end
const CODE_TAIL = 8 * 1024;

let log = null;
let decoder = null;
// null: not connected, false: not supported, true: receiving
let receiving = null;
let characteristic = null;

function onNotification({ target }) {
  log.append(decoder.decode(target.value, { stream: true }));
}

function status() {
  if (receiving === true) return 'Showing what the badge prints: its log and the output of Lua scripts.';
  if (receiving === false) {
    return 'The firmware on this badge has no console. Update it to see its output here. ' +
      'If you just did, disconnect and connect again.';
  }
  return app.ready ? '' : 'Connect a badge to see what it prints.';
}

function update() {
  for (const node of document.querySelectorAll('.console-status')) node.textContent = status();
  $('#console-download').disabled = !log.text;
  $('#console-clear').disabled = !log.text;
}

// Call after the other services are connected, as Android only handles one GATT operation at a time.
// Never throws, the console is optional.
export async function connectConsole() {
  try {
    await subscribe();
  } catch (error) {
    if (error.name === 'NotFoundError') {
      receiving = false;
    } else if (app.smp.connected) {
      notify(`Could not show the badge's console: ${error.message}`, 'error');
    }
    update();
  }
}

async function subscribe() {
  const service = await app.smp.device.gatt.getPrimaryService(NUS_SERVICE);
  characteristic = await service.getCharacteristic(NUS_TX);
  decoder = new TextDecoder();
  // avoid adding the listener twice on a reconnect
  characteristic.removeEventListener('characteristicvaluechanged', onNotification);
  characteristic.addEventListener('characteristicvaluechanged', onNotification);
  // the badge first sends its buffered output
  log.mark('connected');
  await characteristic.startNotifications();
  receiving = true;
  update();
}

function disconnected() {
  receiving = null;
  if (decoder) log.append(decoder.decode());
  decoder = null;
  update();
}

export function setupConsole() {
  log = new LogView('cool-s-console', [{ pre: $('#console-output') }, { pre: $('#code-console'), tail: CODE_TAIL }], update);
  $('#console-clear').addEventListener('click', () => log.clear());
  $('#code-console-clear').addEventListener('click', () => log.clear());
  $('#console-download').addEventListener('click', () => log.download());
  // only rendered while open
  $('#code-console-box').addEventListener('toggle', () => log.render());
  app.smp.addEventListener('disconnect', disconnected);
  app.addEventListener('change', update);
  update();

  // called when the tab is shown
  return () => log.show();
}
