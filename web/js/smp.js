// SMP (Simple Management Protocol) over Web Bluetooth.

import { encode, decode } from './cbor.js';

const SERVICE = '8d53dc1d-1db7-4cd3-868b-8a527460aa84';
const CHARACTERISTIC = 'da2e7828-fbce-4e01-ae9e-261174997c48';
const NAME_PREFIX = 'LED_BLE_';
// name of the firmware loader
export const LOADER_NAME = 'LED_BLE_UPDATE';
// The iPixel app's service, used for live preview.
// Full UUIDs, as Bluefy cannot parse the short form.
export const IPIXEL_SERVICE = '000000fa-0000-1000-8000-00805f9b34fb';
// Nordic UART Service, for console output
export const NUS_SERVICE = '6e400001-b5a3-f393-e0a9-e50e24dcca9e';

const HEADER_SIZE = 8;
const VERSION_2 = 1 << 3;
export const READ = 0;
export const WRITE = 2;

// 20 bytes always fit, 512 is the largest value Web Bluetooth can write
const MIN_FRAGMENT = 20;
const MAX_FRAGMENT = 512;
const CONNECT_TIMEOUT = 20000;
const CONNECT_ATTEMPTS = 3;
const RETRY_DELAY = 1000;
const REQUEST_TIMEOUT = 10000;
// results in a 494 byte echo response
const PROBE_LENGTH = 480;
// stores the id of the last badge
const REMEMBER_KEY = 'cool-s-badge';
// how long to look for the last badge
const ADVERTISEMENT_WAIT = 8000;
const NO_RESPONSE = 'The badge stopped responding. Connect again to retry.';

export const RC = { NO_MEMORY: 2, INVALID: 3, NOT_FOUND: 5, BAD_STATE: 6, NOT_SUPPORTED: 8, BUSY: 10, ACCESS_DENIED: 11 };

const RC_TEXT = [
  'OK', 'Unknown error', 'Out of memory or space', 'Invalid request', 'Timed out', 'Not found',
  'Not possible in the current state', 'Response too large', 'Not supported by this firmware',
  'Corrupt request', 'Busy', 'Access denied',
];

const GROUP_TEXT = {
  1: {
    9: 'No free firmware slot. Restart the badge and try again',
    12: 'Writing to flash failed',
    13: 'Erasing flash failed',
    23: 'The file is not a firmware image',
    28: 'Another update is already pending. Restart the badge and try again',
    29: 'The firmware image is not bootable on this badge',
    30: 'The firmware image is too large',
  },
  8: {
    2: 'Invalid file name',
    3: 'File not found',
    7: 'Reading the file failed',
    10: 'Writing the file failed. The storage may be full',
    14: 'The storage is not available',
    15: 'The storage is read-only',
  },
};

// Returns a previously allowed device if it is in range, else null. Connecting to one out of range can hang,
// so wait for an advertisement where the browser supports it.
export async function knownDevice(id) {
  if (!id || !navigator.bluetooth?.getDevices) return null;
  let device;
  try {
    device = (await navigator.bluetooth.getDevices()).find((known) => known.id === id);
  } catch {
    return null;
  }
  return device && (await advertising(device)) ? device : null;
}

async function advertising(device) {
  if (!device.watchAdvertisements) return true;
  const controller = new AbortController();
  try {
    const seen = new Promise((resolve) => {
      device.addEventListener('advertisementreceived', () => resolve(true), { once: true });
    });
    await device.watchAdvertisements({ signal: controller.signal });
    return await Promise.race([seen, new Promise((resolve) => setTimeout(resolve, ADVERTISEMENT_WAIT, false))]);
  } catch {
    return true;
  } finally {
    controller.abort();
  }
}

export class SmpError extends Error {
  // null for generic MCUmgr result codes
  constructor(rc, group = null) {
    const text = group === null ? RC_TEXT[rc] : GROUP_TEXT[group]?.[rc];
    super(`${text ?? `The badge reported error ${group ?? 'mcumgr'}/${rc}`}.`);
    this.name = 'SmpError';
    this.rc = rc;
    this.group = group;
  }
}

// Some browsers only have writeValue.
export const writeWithoutResponse = (characteristic, data) => (characteristic.writeValueWithoutResponse
  ? characteristic.writeValueWithoutResponse(data) : characteristic.writeValue(data));
export const writeWithResponse = (characteristic, data) => (characteristic.writeValueWithResponse
  ? characteristic.writeValueWithResponse(data) : characteristic.writeValue(data));

function withTimeout(promise, ms, message, onTimeout) {
  let timer;
  const timeout = new Promise((_, reject) => {
    timer = setTimeout(() => {
      reject(new Error(typeof message === 'function' ? message() : message));
      onTimeout();
    }, ms);
  });
  return Promise.race([promise, timeout]).finally(() => clearTimeout(timer));
}

export class SmpClient extends EventTarget {
  device = null;
  connected = false;
  bufferSize = 256;
  fragmentSize = MIN_FRAGMENT;

  #characteristic = null;
  #queue = Promise.resolve();
  #sequence = 0;
  #pending = null;
  #received = new Uint8Array(0);
  #firstNotification = 0;
  // received sizes, reported on a timeout
  #chunks = [];

  async choose() {
    this.use(await navigator.bluetooth.requestDevice({
      filters: [{ namePrefix: NAME_PREFIX }],
      optionalServices: [SERVICE, IPIXEL_SERVICE, NUS_SERVICE],
    }));
  }

  /* The last badge, if the browser still allows access and it is in range, else null. */
  async remembered() {
    let id;
    try {
      id = localStorage.getItem(REMEMBER_KEY);
    } catch {
      return null;
    }
    return knownDevice(id);
  }

  // Opens the device picker for the firmware loader, needs a click.
  async chooseLoader() {
    return navigator.bluetooth.requestDevice({
      filters: [{ name: LOADER_NAME }],
      optionalServices: [SERVICE],
    });
  }

  // Whether to reconnect to this badge after a reload.
  remember(on) {
    try {
      if (on && this.device) localStorage.setItem(REMEMBER_KEY, this.device.id);
      else localStorage.removeItem(REMEMBER_KEY);
    } catch {
      // storage is blocked
    }
  }

  use(device) {
    if (device !== this.device) {
      if (this.device) {
        this.disconnect();
        this.device.removeEventListener('gattserverdisconnected', this.#onDisconnect);
      }
      this.device = device;
      device.addEventListener('gattserverdisconnected', this.#onDisconnect);
    }
  }

  async connect() {
    const { gatt } = this.device;
    try {
      // Android often fails the first attempt (GATT status 133).
      for (let attempt = 1; ; attempt++) {
        let timedOut = false;
        try {
          await withTimeout(
            this.#open(gatt), CONNECT_TIMEOUT, 'Connecting to the badge timed out.',
            () => { timedOut = true; gatt.disconnect(); },
          );
          break;
        } catch (error) {
          if (timedOut || attempt >= CONNECT_ATTEMPTS) throw error;
          if (gatt.connected) gatt.disconnect();
          await new Promise((resolve) => setTimeout(resolve, RETRY_DELAY * attempt));
        }
      }
      await this.#negotiate();
      if (!this.#characteristic) throw new Error('The connection was lost while connecting.');
    } catch (error) {
      this.disconnect();
      if (error.name === 'NotFoundError') {
        throw new Error('This device has no firmware management service, so it is probably not a Cool-S badge.');
      }
      if (error.name === 'NetworkError') {
        throw new Error(`Could not connect to the badge (${error.message}). ` +
          'Make sure no other app is connected to it, then try again.');
      }
      throw error;
    }
    this.connected = true;
  }

  async #open(gatt) {
    const server = await gatt.connect();
    const service = await server.getPrimaryService(SERVICE);
    const characteristic = await service.getCharacteristic(CHARACTERISTIC);
    // avoid adding the listener twice on a reconnect
    characteristic.removeEventListener('characteristicvaluechanged', this.#onNotification);
    characteristic.addEventListener('characteristicvaluechanged', this.#onNotification);
    await characteristic.startNotifications();
    this.#characteristic = characteristic;
  }

  // Web Bluetooth does not expose the MTU, and some systems silently cut writes that are too long.
  // Request a long echo and derive the MTU from the size of its first notification.
  async #negotiate() {
    this.bufferSize = 256;
    this.fragmentSize = MIN_FRAGMENT;
    try {
      const params = await this.request(READ, 0, 6);
      if (params.buf_size) this.bufferSize = params.buf_size;
    } catch (error) {
      if (!(error instanceof SmpError)) throw error;
    }

    // The echo has to stay under 512 bytes, as Android drops longer notifications.
    if (this.bufferSize < 600) return; // no room for the probe
    try {
      await this.request(WRITE, 0, 0, { d: '-'.repeat(PROBE_LENGTH) });
    } catch (error) {
      // a firmware loader without echo, its short answer leads to small fragments
      if (!(error instanceof SmpError)) throw error;
    }
    this.fragmentSize = Math.min(MAX_FRAGMENT, Math.max(MIN_FRAGMENT, this.#firstNotification));
  }

  disconnect() {
    if (this.device?.gatt.connected) this.device.gatt.disconnect();
    this.#onDisconnect();
  }

  #onDisconnect = () => {
    const wasConnected = this.connected;
    this.connected = false;
    this.#characteristic = null;
    this.#pending?.reject(new Error('The connection to the badge was lost.'));
    if (wasConnected) this.dispatchEvent(new Event('disconnect'));
  };

  // One request at a time, the badge has a single reassembly buffer.
  request(op, group, id, payload = {}, timeout = REQUEST_TIMEOUT) {
    const result = this.#queue.then(() => this.#exchange(op, group, id, payload, timeout));
    this.#queue = result.catch(() => {});
    return result;
  }

  async #exchange(op, group, id, payload, timeout) {
    const characteristic = this.#characteristic;
    if (!characteristic) throw new Error('The badge is not connected.');

    const body = encode(payload);
    const packet = new Uint8Array(HEADER_SIZE + body.length);
    if (packet.length > this.bufferSize) throw new Error('The request is too large for the badge.');

    const sequence = (this.#sequence = (this.#sequence + 1) & 0xff);
    const view = new DataView(packet.buffer);
    view.setUint8(0, VERSION_2 | op);
    view.setUint16(2, body.length);
    view.setUint16(4, group);
    view.setUint8(6, sequence);
    view.setUint8(7, id);
    packet.set(body, HEADER_SIZE);

    this.#received = new Uint8Array(0);
    this.#firstNotification = 0;
    this.#chunks = [];
    const response = new Promise((resolve, reject) => {
      this.#pending = { sequence, group, id, resolve, reject };
    });

    const send = async () => {
      try {
        for (let at = 0; at < packet.length; at += this.fragmentSize) {
          await writeWithoutResponse(characteristic, packet.slice(at, at + this.fragmentSize));
        }
      } catch (error) {
        this.disconnect();
        throw error;
      }
    };

    try {
      // After a lost fragment the badge waits for the rest until the link is closed, so disconnect.
      const [, result] = await withTimeout(
        Promise.all([send(), response]), timeout,
        () => `${NO_RESPONSE} (Request ${group}/${id}, ${packet.length} bytes. ` +
          `Received ${this.#chunks.length} notifications: ${this.#chunks.join(', ') || 'none'}.)`,
        () => this.disconnect(),
      );
      if (result.err) throw new SmpError(result.err.rc, result.err.group);
      if (result.rc) throw new SmpError(result.rc);
      return result;
    } finally {
      this.#pending = null;
    }
  }

  #onNotification = ({ target }) => {
    if (!this.#pending) return;
    const { buffer, byteOffset, byteLength } = target.value;
    const chunk = new Uint8Array(buffer, byteOffset, byteLength);
    this.#firstNotification ||= byteLength;
    this.#chunks.push(this.#received.length === 0 && byteLength >= HEADER_SIZE
      ? `${byteLength}[${HEADER_SIZE + new DataView(buffer, byteOffset, byteLength).getUint16(2)}]`
      : String(byteLength));

    const data = new Uint8Array(this.#received.length + byteLength);
    data.set(this.#received);
    data.set(chunk, this.#received.length);
    this.#received = data;
    if (data.length < HEADER_SIZE) return;

    const view = new DataView(data.buffer);
    const end = HEADER_SIZE + view.getUint16(2);
    if (data.length < end) return;
    this.#received = new Uint8Array(0);

    const { sequence, group, id, resolve, reject } = this.#pending;
    if (view.getUint16(4) !== group || data[6] !== sequence || data[7] !== id) return;
    try {
      resolve(decode(data.subarray(HEADER_SIZE, end)));
    } catch (error) {
      reject(error);
    }
  };
}
