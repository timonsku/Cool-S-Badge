// Badge commands on top of SmpClient

import { encode } from './cbor.js';
import { READ, WRITE, RC, SmpError, IPIXEL_SERVICE, writeWithResponse } from './smp.js';

const GROUP = { OS: 0, IMAGE: 1, STAT: 2, FS: 8, MEDIA: 64 };
const OS = { RESET: 5, BOOTLOADER_INFO: 8 };
// mcuboot_mode in the bootloader info
const MODE_FIRMWARE_LOADER = 7;
// boot mode that starts the firmware loader
const BOOT_MODE_LOADER = 1;
const IMAGE = { STATE: 0, UPLOAD: 1 };
const FS = { FILE: 0, CLOSE: 4 };
const MEDIA = {
  INFO: 0, LIST: 1, PREPARE: 2, COMMIT: 3, DELETE: 4, PREVIEW: 5, WALK: 6, PUT: 7, RUN: 8, SCRIPT: 9, FORMAT: 10,
  SETTINGS: 11, SET_SETTINGS: 12, BATTERY: 13, MKDIR: 14, REMOVE: 15, RENAME: 16, BLOCKED: 17,
  BLOCK: 18, UNBLOCK: 19,
}; // cool-s-firmware/src/media_mgmt.c

const MOUNT = '/lfs1';

const FS_ERR_NOT_FOUND = 3;
const isNotFound = (error) => error instanceof SmpError &&
  (error.group === null ? error.rc === RC.NOT_FOUND : error.group === GROUP.FS && error.rc === FS_ERR_NOT_FOUND);
const UPLOAD_PATH = `${MOUNT}/.upload`;
const fullPath = (path) => `${MOUNT}${path && `/${path}`}`;

// the first firmware chunk waits for the slot to be erased
const ERASE_TIMEOUT = 120000;
const FLASH_TIMEOUT = 20000;
// may wait for button presses
const ACTIVATE_TIMEOUT = 45000;
// returned when update_approval.c refuses to activate an image
const IMAGE_ERR_UNKNOWN = 1;
const MAX_DOWNLOAD = 1024 * 1024;
const IPIXEL_WRITE = '0000fa02-0000-1000-8000-00805f9b34fb';
// has to match cool-s-firmware/src/preview.h
export const PREVIEW_MAX = 16 * 1024;

export class Badge {
  #pixelWriter = null;

  constructor(smp) {
    this.smp = smp;
    smp.addEventListener('disconnect', () => { this.#pixelWriter = null; });
  }

  // Shows one pixel through the iPixel app's live drawing packet, without saving anything.
  // Packet: length, 0, command 5, type 1, 0, R, G, B, x, y. The badge takes x as the LED index.
  // Never send its "stop drawing" packet, it would save the LEDs as default.png.
  async showPixel(index, color) {
    if (!this.#pixelWriter) {
      const service = await this.smp.device.gatt.getPrimaryService(IPIXEL_SERVICE);
      this.#pixelWriter = await service.getCharacteristic(IPIXEL_WRITE);
    }
    const packet = Uint8Array.of(10, 0, 5, 1, 0, color >> 16, color >> 8, color, index, 0);
    // with a response, so writes are not dropped and cannot pile up
    await writeWithResponse(this.#pixelWriter, packet);
  }

  // For firmware without settings(). Packet: 5, 0, command 4, 0x80, percent.
  async #ipixelBrightness(percent) {
    if (!this.#pixelWriter) {
      const service = await this.smp.device.gatt.getPrimaryService(IPIXEL_SERVICE);
      this.#pixelWriter = await service.getCharacteristic(IPIXEL_WRITE);
    }
    await writeWithResponse(this.#pixelWriter, Uint8Array.of(5, 0, 4, 0x80, percent));
  }

  // See media_mgmt.c for the fields. null if the firmware has no settings.
  async settings() {
    try {
      return await this.smp.request(READ, GROUP.MEDIA, MEDIA.SETTINGS);
    } catch (error) {
      if (error instanceof SmpError && error.group === null && error.rc === RC.NOT_SUPPORTED) return null;
      throw error;
    }
  }

  // accepts any of the fields of settings()
  async setSettings(changes) {
    try {
      await this.smp.request(WRITE, GROUP.MEDIA, MEDIA.SET_SETTINGS, changes);
    } catch (error) {
      if (error instanceof SmpError && error.group === null && error.rc === RC.INVALID) {
        throw new Error('The badge did not accept that setting.');
      }
      throw error;
    }
  }

  // [{ name, hash }] of the scripts the badge does not take from others
  async blockedScripts() {
    const found = [];
    for (let skip = 0; skip !== undefined;) {
      const { scripts, next } = await this.smp.request(READ, GROUP.MEDIA, MEDIA.BLOCKED, { skip });
      for (let i = 0; i < scripts.length; i += 2) found.push({ name: scripts[i], hash: scripts[i + 1] });
      skip = next;
    }
    return found;
  }

  // hash: the SHA-256 of the file
  async blockScript(name, hash) {
    await this.smp.request(WRITE, GROUP.MEDIA, MEDIA.BLOCK, { name, hash });
  }

  async unblockScript(hash) {
    await this.smp.request(WRITE, GROUP.MEDIA, MEDIA.UNBLOCK, { hash });
  }

  // legacy: use the iPixel packet
  setBrightness(percent, legacy) {
    return legacy ? this.#ipixelBrightness(percent) : this.setSettings({ brightness: percent });
  }

  // { usb, mv?, percent? }, null if not supported
  async battery() {
    try {
      return await this.smp.request(READ, GROUP.MEDIA, MEDIA.BATTERY);
    } catch (error) {
      if (error instanceof SmpError && error.group === null && error.rc === RC.NOT_SUPPORTED) return null;
      throw error;
    }
  }

  // images: the result of images()
  async firmwareInfo(images) {
    let fields;
    try {
      ({ fields } = await this.smp.request(READ, GROUP.STAT, 0, { name: 'smp_svr_stats' }));
    } catch (error) {
      if (!(error instanceof SmpError)) throw error;
    }
    // Without statistics it is either old firmware or the firmware loader
    const inLoader = !fields && (await this.#bootloaderMode()) === MODE_FIRMWARE_LOADER;
    // the firmware loader does not report its board, but rev2 has SHA-512 hashes
    const loaderRev = images.some((image) => image.hash?.length === 64) ? 2 : 1;
    return {
      version: fields?.version_major === undefined ? null : `${fields.version_major}.${fields.version_minor}`,
      // uploads need button presses
      needsPresses: fields?.upload_approval === 1,
      // firmware that does not report a board is rev1
      soc: (inLoader ? loaderRev : fields?.board_rev) === 2 ? 'nrf54lm20a' : 'nrf52840',
      // updates go through the firmware loader
      fwLoader: fields?.fw_loader === 1 || inLoader,
      inLoader,
    };
  }

  // null if not supported
  async #bootloaderMode() {
    try {
      const { mode } = await this.smp.request(READ, GROUP.OS, OS.BOOTLOADER_INFO, { query: 'mode' });
      return mode ?? null;
    } catch (error) {
      if (!(error instanceof SmpError)) throw error;
      return null;
    }
  }

  // null if not supported
  async storage() {
    try {
      return await this.smp.request(READ, GROUP.MEDIA, MEDIA.INFO);
    } catch (error) {
      if (error instanceof SmpError && error.group === null && error.rc === RC.NOT_SUPPORTED) return null;
      throw error;
    }
  }

  // null if the firmware does not support the folder
  async list(dir) {
    const found = [];
    let skip = 0;
    for (;;) {
      let response;
      try {
        response = await this.smp.request(READ, GROUP.MEDIA, MEDIA.LIST, { dir, skip });
      } catch (error) {
        if (skip === 0 && error instanceof SmpError && error.group === null && error.rc === RC.INVALID) return null;
        throw error;
      }
      const { files, next } = response;
      for (let i = 0; i < files.length; i += 2) found.push({ name: files[i], size: files[i + 1] });
      if (!(next > skip)) break;
      skip = next;
    }
    return found.sort((a, b) => a.name.localeCompare(b.name, undefined, { numeric: true }));
  }

  // The stock group mixes up offsets if a new transfer to the same path starts
  // before the previous file is closed.
  closeFile() {
    return this.smp.request(WRITE, GROUP.FS, FS.CLOSE, {}, FLASH_TIMEOUT);
  }

  async prepareUpload(dir) {
    await this.closeFile();
    await this.smp.request(WRITE, GROUP.MEDIA, MEDIA.PREPARE, { dir }, FLASH_TIMEOUT);
  }

  // Writes directly to path, so a dropped link leaves a partial file. Use upload() for media.
  async #writeFile(path, data, onProgress) {
    let off = 0;
    while (off < data.length) {
      const request = { name: path, off, ...(off === 0 && { len: data.length }) };
      const end = off + this.#room(request, data.length - off);
      const response = await this.smp.request(
        WRITE, GROUP.FS, FS.FILE, { ...request, data: data.subarray(off, end) }, FLASH_TIMEOUT,
      );
      if (response.off !== end) throw new Error('The badge lost track of the upload. Please try again.');
      off = end;
      onProgress(off / data.length);
    }
    await this.closeFile();
  }

  // call prepareUpload() first
  async upload(dir, name, data, onProgress) {
    try {
      await this.#writeFile(UPLOAD_PATH, data, onProgress);
      await this.smp.request(WRITE, GROUP.MEDIA, MEDIA.COMMIT, { dir, name, size: data.length }, FLASH_TIMEOUT);
    } catch (error) {
      // free the space of the partial upload
      if (this.smp.connected) await this.prepareUpload(dir).catch(() => {});
      if (error instanceof SmpError && error.group === null && [RC.BAD_STATE, RC.NO_MEMORY].includes(error.rc)) {
        throw new Error('The badge could not store the whole file. The storage is probably full.');
      }
      throw error;
    }
  }

  async download(dir, name, signal) {
    const data = await this.readFile(`${dir}/${name}`, signal);
    if (!data) throw new Error('File not found.');
    return data;
  }

  // Files and folders in a folder relative to the root, hidden ones left out: [{ name, isDir, size }].
  // null if not supported.
  async entries(path = '') {
    const found = [];
    let skip = 0;
    for (;;) {
      let response;
      try {
        response = await this.smp.request(READ, GROUP.MEDIA, MEDIA.WALK, { path: fullPath(path), skip });
      } catch (error) {
        if (skip === 0 && error instanceof SmpError && error.group === null && error.rc === RC.NOT_SUPPORTED) return null;
        throw error;
      }
      const { entries, next } = response;
      for (let i = 0; i < entries.length; i += 3) {
        const [name, isDir, size] = entries.slice(i, i + 3);
        found.push({ name, isDir, size });
      }
      if (!(next > skip)) break;
      skip = next;
    }
    return found;
  }

  // All files below a path relative to the root, hidden ones left out. null if not supported.
  async walk(path = '') {
    const entries = await this.entries(path);
    if (!entries) return null;
    const found = [];
    for (const { name, isDir, size } of entries) {
      const child = path ? `${path}/${name}` : name;
      if (isDir) found.push(...(await this.walk(child)));
      else found.push({ path: child, size });
    }
    return found;
  }

  // The file manager's commands, with paths relative to the root. Firmware without them
  // answers NOT_SUPPORTED.
  async mkdir(path) {
    await this.#fileCommand(MEDIA.MKDIR, { path: fullPath(path) }, 'There is already something of that name.');
  }

  // folders have to be empty
  async removePath(path) {
    await this.#fileCommand(MEDIA.REMOVE, { path: fullPath(path) }, 'The folder is not empty.');
  }

  // also moves, and updates the settings
  async rename(from, to) {
    await this.#fileCommand(MEDIA.RENAME, { from: fullPath(from), to: fullPath(to) },
      'There is already something of that name.');
  }

  async #fileCommand(id, body, badStateText) {
    await this.closeFile();
    try {
      await this.smp.request(WRITE, GROUP.MEDIA, id, body, FLASH_TIMEOUT);
    } catch (error) {
      if (error instanceof SmpError && error.group === null && error.rc === RC.BAD_STATE) throw new Error(badStateText);
      if (error instanceof SmpError && error.group === null && error.rc === RC.NOT_SUPPORTED) {
        throw new Error('The firmware on this badge cannot do this yet. Update it first.');
      }
      throw error;
    }
  }

  // Writes a file atomically, creating missing folders. Needs firmware with walk().
  async put(path, data, onProgress) {
    await this.closeFile();
    try {
      await this.#writeFile(UPLOAD_PATH, data, onProgress);
      await this.smp.request(WRITE, GROUP.MEDIA, MEDIA.PUT, { path: `${MOUNT}/${path}`, size: data.length }, FLASH_TIMEOUT);
    } catch (error) {
      if (this.smp.connected) await this.closeFile().catch(() => {});
      if (error instanceof SmpError && error.group === null && [RC.BAD_STATE, RC.NO_MEMORY].includes(error.rc)) {
        throw new Error('The badge could not store the whole file. The storage is probably full.');
      }
      throw error;
    }
  }

  // For firmware without put(). Not atomic, a dropped link leaves a partial file.
  async putInRoot(name, data, onProgress) {
    await this.closeFile();
    try {
      await this.#writeFile(`${MOUNT}/${name}`, data, onProgress);
    } catch (error) {
      if (this.smp.connected) await this.closeFile().catch(() => {});
      throw error;
    }
  }

  // relative to the root, null if there is no such file
  async readFile(path, signal) {
    await this.closeFile();
    try {
      let data = null;
      let off = 0;
      do {
        signal?.throwIfAborted();
        let part;
        try {
          part = await this.smp.request(READ, GROUP.FS, FS.FILE, { name: `${MOUNT}/${path}`, off });
        } catch (error) {
          if (off === 0 && isNotFound(error)) return null;
          throw error;
        }
        if (data === null) {
          if (!(part.len <= MAX_DOWNLOAD)) throw new Error('The badge reported an invalid file size.');
          data = new Uint8Array(part.len);
        }
        if (off < data.length && !part.data?.length) throw new Error('The file ended early.');
        data.set(part.data, off);
        off += part.data.length;
      } while (off < data.length);
      return data;
    } finally {
      if (this.smp.connected) await this.closeFile().catch(() => {});
    }
  }

  // Plays a GIF from RAM without saving it.
  async previewGif(data) {
    try {
      let off = 0;
      while (off < data.length) {
        const request = { off, ...(off === 0 && { len: data.length }) };
        const end = off + this.#room(request, data.length - off);
        const response = await this.smp.request(
          WRITE, GROUP.MEDIA, MEDIA.PREVIEW, { ...request, data: data.subarray(off, end) },
        );
        if (response.off !== end) throw new Error('The badge lost track of the preview.');
        off = end;
      }
    } catch (error) {
      if (error instanceof SmpError && error.group === null && error.rc === RC.NOT_SUPPORTED) {
        throw new Error('The firmware on this badge cannot play animation previews. Update it to see them on the badge.');
      }
      throw error;
    }
  }

  // stops the preview, its last frame stays
  endPreview() {
    return this.smp.request(WRITE, GROUP.MEDIA, MEDIA.PREVIEW, { len: 0 });
  }

  // Runs the script <dir>/<name> on the badge. False if not supported.
  async runScript(dir, name) {
    try {
      await this.smp.request(WRITE, GROUP.MEDIA, MEDIA.RUN, { dir, name });
      return true;
    } catch (error) {
      if (error instanceof SmpError && error.group === null && error.rc === RC.NOT_SUPPORTED) return false;
      throw error;
    }
  }

  // { running, path, error } of the last script, null if not supported
  async scriptStatus() {
    try {
      return await this.smp.request(READ, GROUP.MEDIA, MEDIA.SCRIPT, {});
    } catch (error) {
      if (error instanceof SmpError && error.group === null && error.rc === RC.NOT_SUPPORTED) return null;
      throw error;
    }
  }

  async remove(dir, name) {
    await this.closeFile();
    await this.smp.request(WRITE, GROUP.MEDIA, MEDIA.DELETE, { dir, name }, FLASH_TIMEOUT);
  }

  async images() {
    const { images } = await this.smp.request(READ, GROUP.IMAGE, IMAGE.STATE);
    return images ?? [];
  }

  async uploadImage(data, sha, onProgress) {
    let off = 0;
    let stalls = 0;
    while (off < data.length) {
      const request = { off, ...(off === 0 && { image: 0, len: data.length, sha }) };
      let size = this.#room(request, data.length - off);
      if (off + size < data.length) size -= size % 4; // flash word aligned

      const response = await this.smp.request(
        WRITE, GROUP.IMAGE, IMAGE.UPLOAD, { ...request, data: data.subarray(off, off + size) },
        off === 0 ? ERASE_TIMEOUT : FLASH_TIMEOUT,
      );
      // the badge names the next offset, to resume interrupted uploads
      const next = response.off;
      if (!Number.isInteger(next) || next > data.length) {
        throw new Error('The badge sent an invalid upload offset.');
      }
      stalls = next > off ? 0 : stalls + 1;
      if (stalls > 3) throw new Error('The firmware upload is not making progress.');
      off = next;
      onProgress(off / data.length);
    }
  }

  // Boots an image once. MCUboot reverts to the previous one unless it confirms itself.
  testImage(hash) {
    return this.smp.request(WRITE, GROUP.IMAGE, IMAGE.STATE, { hash, confirm: false }, ACTIVATE_TIMEOUT);
  }

  isNotApproved(error) {
    if (!(error instanceof SmpError)) return false;
    // also when restarting into the firmware loader is refused
    if (error.group === null) return error.rc === RC.ACCESS_DENIED;
    return error.group === GROUP.IMAGE && error.rc === IMAGE_ERR_UNKNOWN;
  }

  reset() {
    return this.smp.request(WRITE, GROUP.OS, OS.RESET);
  }

  // restarts into the firmware loader, needs button presses
  enterLoader() {
    return this.smp.request(WRITE, GROUP.OS, OS.RESET, { boot_mode: BOOT_MODE_LOADER }, ACTIVATE_TIMEOUT);
  }

  // Restarts the badge and erases its storage.
  async formatStorage() {
    await this.closeFile();
    try {
      await this.smp.request(WRITE, GROUP.MEDIA, MEDIA.FORMAT);
    } catch (error) {
      if (error instanceof SmpError && error.group === null && error.rc === RC.NOT_SUPPORTED) {
        throw new Error('The firmware on this badge cannot erase its storage. Update it to v0.7 or newer.');
      }
      if (error instanceof SmpError && error.group === null && error.rc === RC.BUSY) {
        throw new Error('The badge is still testing its new firmware. Try again in a minute.');
      }
      throw error;
    }
  }

  // bytes of data that still fit in the packet
  #room(request, remaining) {
    const overhead = 8 + encode({ ...request, data: new Uint8Array(0) }).length + 2;
    return Math.min(remaining, this.smp.bufferSize - overhead);
  }
}
