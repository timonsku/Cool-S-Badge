// The badge's USB serial port over Web Serial. Its log and SMP frames share the port.

import { encode, decode } from './cbor.js';
import { SmpError, READ } from './smp.js';

const ZEPHYR = 0x2fe3;
const NORDIC = 0x1915;
// the USB recovery of rev2, rev1's has the same ids as the firmware
const REV2_RECOVERY = 0x8523;
const FILTERS = [{ usbVendorId: ZEPHYR }, { usbVendorId: NORDIC, usbProductId: REV2_RECOVERY }];

const HEADER_SIZE = 8;
// base64 characters per line, MCUboot takes lines of up to 128 bytes
const LINE_LENGTH = 124;
const REQUEST_TIMEOUT = 5000;
const OPEN_ATTEMPTS = 5;
const RETRY_DELAY = 500;
const LOOK_INTERVAL = 1000;

const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

const isBadge = (port) => {
  const { usbVendorId, usbProductId } = port.getInfo();
  return FILTERS.some((ids) => ids.usbVendorId === usbVendorId && (ids.usbProductId ?? usbProductId) === usbProductId);
};

// CRC-16/XMODEM
function crc16(bytes) {
  let crc = 0;
  for (const byte of bytes) {
    crc ^= byte << 8;
    for (let i = 0; i < 8; i++) crc = (crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1) & 0xffff;
  }
  return crc;
}

// Splits what arrives into text and SMP packets. A packet is base64 in lines that start with
// 06 09, or 04 14 for its further lines.
class Demux {
  #onText;
  #onPacket;
  #decoder = new TextDecoder();
  #escape = '';
  #marker = 0;
  #line = null;
  #data = [];

  constructor(onText, onPacket) {
    this.#onText = onText;
    this.#onPacket = onPacket;
  }

  push(bytes) {
    const text = [];
    for (const byte of bytes) {
      if (this.#line !== null) {
        if (byte === 0x0a) this.#endLine();
        else this.#line += String.fromCharCode(byte);
        // not a frame after all
        if (this.#line?.length > 2 * LINE_LENGTH) this.#line = null;
        continue;
      }
      const marker = this.#marker;
      this.#marker = 0;
      if ((marker === 0x06 && byte === 0x09) || (marker === 0x04 && byte === 0x14)) {
        if (marker === 0x06) this.#data = [];
        this.#line = '';
      } else if (byte === 0x06 || byte === 0x04) {
        this.#marker = byte;
      } else {
        text.push(byte);
      }
    }
    if (text.length) this.#print(Uint8Array.from(text));
  }

  // without the shell's colors and cursor movements
  #print(bytes) {
    const text = this.#escape + this.#decoder.decode(bytes, { stream: true });
    const cut = text.search(/\x1b(\[[0-9;?]*)?$/);
    this.#escape = cut < 0 ? '' : text.slice(cut);
    const clean = (cut < 0 ? text : text.slice(0, cut)).replace(/\x1b\[[0-9;?]*[A-Za-z]|[\x00-\x08\x0b-\x1f\x7f]/g, '');
    if (clean) this.#onText(clean);
  }

  #endLine() {
    const line = this.#line;
    this.#line = null;
    try {
      for (const char of atob(line.trim())) this.#data.push(char.charCodeAt(0));
    } catch {
      this.#data = [];
      return;
    }
    if (this.#data.length < 2) return;
    const end = 2 + (this.#data[0] << 8 | this.#data[1]);
    if (this.#data.length < end) return;
    const packet = Uint8Array.from(this.#data.slice(2, end));
    this.#data = [];
    if (packet.length >= HEADER_SIZE + 2 && crc16(packet) === 0) this.#onPacket(packet.subarray(0, -2));
  }
}

function toFrames(packet) {
  const raw = new Uint8Array(packet.length + 4);
  const view = new DataView(raw.buffer);
  view.setUint16(0, packet.length + 2);
  raw.set(packet, 2);
  view.setUint16(packet.length + 2, crc16(packet));
  const base64 = btoa(String.fromCharCode(...raw));
  let frames = '';
  for (let at = 0; at < base64.length; at += LINE_LENGTH) {
    frames += `${at ? '\x04\x14' : '\x06\x09'}${base64.slice(at, at + LINE_LENGTH)}\n`;
  }
  return new TextEncoder().encode(frames);
}

// Events: 'text' with the output in detail, 'change' when connected, waiting or both changed.
export class SerialClient extends EventTarget {
  connected = false;
  // looks for the badge to come back after a restart
  waiting = false;

  #port = null;
  #reader = null;
  #reading = null;
  #opening = false;
  #sequence = 0;
  #pending = null;
  #queue = Promise.resolve();
  // ports of other devices, not taken for the restarted badge
  #others = new Set();

  // 'nrf52840' (rev1) or 'nrf54lm20a' (rev2), only valid in USB recovery
  get recoverySoc() {
    return this.#port?.getInfo().usbVendorId === NORDIC ? 'nrf54lm20a' : 'nrf52840';
  }

  // Opens the port picker, needs a click.
  async choose() {
    const port = await navigator.serial.requestPort({ filters: FILTERS });
    // the badge may have come back meanwhile
    if (this.connected && port === this.#port) return;
    await this.disconnect();
    await this.#open(port, OPEN_ATTEMPTS);
  }

  async disconnect() {
    this.waiting = false;
    if (this.connected) {
      this.connected = false;
      await this.#reader?.cancel().catch(() => {});
      await this.#reading;
    }
    this.#changed();
  }

  #changed() {
    this.dispatchEvent(new Event('change'));
  }

  async #open(port, attempts) {
    if (this.#opening || this.connected) return;
    this.#opening = true;
    try {
      for (let attempt = 1; ; attempt++) {
        try {
          await port.open({ baudRate: 115200, bufferSize: 4096 });
          break;
        } catch (error) {
          // the system may still be setting up the port of a badge that was just plugged in
          if (attempt >= attempts) throw error;
          await sleep(RETRY_DELAY);
        }
      }
      // the firmware only prints while this is set
      await port.setSignals({ dataTerminalReady: true }).catch(() => {});
      this.#port = port;
      this.connected = true;
      this.waiting = false;
      this.#reading = this.#read(port);
    } finally {
      this.#opening = false;
    }
    this.#changed();
  }

  async #read(port) {
    const demux = new Demux(
      (text) => this.dispatchEvent(new CustomEvent('text', { detail: text })),
      (packet) => this.#onPacket(packet),
    );
    // readable is replaced after errors like an overrun, and null once the badge is gone
    while (this.connected && port.readable) {
      const reader = port.readable.getReader();
      this.#reader = reader;
      try {
        for (;;) {
          const { value, done } = await reader.read();
          if (done) break;
          demux.push(value);
        }
      } catch {
        // handled by the loop's condition
      } finally {
        reader.releaseLock();
      }
    }
    this.#reader = null;
    this.#pending?.reject(new Error('The USB connection to the badge was lost.'));
    await port.close().catch(() => {});
    if (this.connected) {
      this.connected = false;
      this.waiting = true;
      this.#changed();
      this.#lookForBadge(port);
    }
  }

  async #lookForBadge(lost) {
    const present = async () => (await navigator.serial.getPorts())
      .filter((port) => isBadge(port) && port.connected !== false);
    this.#others = new Set((await present()).filter((port) => port !== lost));
    while (this.waiting) {
      await sleep(LOOK_INTERVAL);
      for (const port of await present()) {
        if (!this.waiting || this.#others.has(port)) continue;
        // not ready yet, or used by another program
        await this.#open(port, 1).catch(() => {});
      }
    }
  }

  // One request at a time, the answers come in order.
  request(op, group, id, payload = {}, timeout = REQUEST_TIMEOUT) {
    const result = this.#queue.then(() => this.#exchange(op, group, id, payload, timeout));
    this.#queue = result.catch(() => {});
    return result;
  }

  async #exchange(op, group, id, payload, timeout) {
    if (!this.connected || !this.#port.writable) throw new Error('The badge is not connected over USB.');
    const body = encode(payload);
    const packet = new Uint8Array(HEADER_SIZE + body.length);
    const sequence = (this.#sequence = (this.#sequence + 1) & 0xff);
    const view = new DataView(packet.buffer);
    view.setUint8(0, op);
    view.setUint16(2, body.length);
    view.setUint16(4, group);
    view.setUint8(6, sequence);
    view.setUint8(7, id);
    packet.set(body, HEADER_SIZE);

    let timer;
    const response = new Promise((resolve, reject) => {
      this.#pending = { sequence, group, id, resolve, reject };
      timer = setTimeout(() => {
        const error = new Error('The badge does not answer over USB.');
        error.name = 'TimeoutError';
        reject(error);
      }, timeout);
    });
    const writer = this.#port.writable.getWriter();
    try {
      // a write can hang when the badge stops reading, so the timeout covers it too
      const [, result] = await Promise.all([Promise.race([writer.write(toFrames(packet)), response]), response]);
      if (result.err) throw new SmpError(result.err.rc, result.err.group);
      if (result.rc) throw new SmpError(result.rc);
      return result;
    } finally {
      clearTimeout(timer);
      this.#pending = null;
      writer.releaseLock();
    }
  }

  #onPacket(packet) {
    if (!this.#pending) return;
    const { sequence, group, id, resolve, reject } = this.#pending;
    const view = new DataView(packet.buffer, packet.byteOffset, packet.length);
    if (view.getUint16(4) !== group || packet[6] !== sequence || packet[7] !== id) return;
    try {
      resolve(decode(packet.subarray(HEADER_SIZE)));
    } catch (error) {
      reject(error);
    }
  }

  images(timeout) {
    return this.request(READ, 1, 0, {}, timeout);
  }
}
