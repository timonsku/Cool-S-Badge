// Reads and checks a dfu_application.zip or signed .bin

// The application slot of each badge revision. footer is the space at the end of the slot that is
// reserved for MCUboot. loaderStart and loaderSize are for loaders that come as a plain image.
export const LAYOUTS = {
  // from cool-s-firmware/pm_static.yml
  nrf52840: { name: 'rev1 (nRF52840)', soc: 'nrf52840', board: 'cool_s', slotStart: 0x12000, slotSize: 0x67000, footer: 0x2000, headerSize: 0x200 },
  // from cool_s_nrf52840_loader.dts
  'nrf52840-loader': { name: 'rev1 (nRF52840), large firmware', soc: 'nrf52840', board: 'cool_s', slotStart: 0x32000, slotSize: 0xae000, footer: 0x20, headerSize: 0x200, loaderStart: 0x12000, loaderSize: 0x20000 },
  // from cool_s_rev2_nrf54lm20a_cpuapp.dts
  nrf54lm20a: { name: 'rev2 (nRF54LM20A)', soc: 'nrf54lm20a', board: 'cool_s_rev2', slotStart: 0x12000, slotSize: 0x14b000, footer: 0, headerSize: 0x800 },
};
const MAX_FILE_SIZE = 4 * 1024 * 1024;

const IMAGE_MAGIC = 0x96f3b83d;
const TLV_INFO_MAGIC = 0x6907;
// SHA-256 on rev1, SHA-512 on rev2
const TLV_HASHES = { 0x10: 'SHA-256', 0x12: 'SHA-512' };
const FLAGS_UNUSABLE = 0x04 | 0x08 | 0x10; // encrypted or non-bootable
const FLAG_ROM_FIXED = 0x100;

export const toHex = (bytes) => Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join('');

const sha256 = async (bytes) => new Uint8Array(await crypto.subtle.digest('SHA-256', bytes));

export async function readFirmware(file) {
  if (file.size > MAX_FILE_SIZE) throw new Error('This file is far too large to be badge firmware.');
  try {
    let data = new Uint8Array(await file.arrayBuffer());
    let soc = null;
    let installer = false;
    if (data[0] === 0x50 && data[1] === 0x4b) ({ data, soc, installer } = await imageFromPackage(data));
    const { target, loader } = kindOfImage(data, soc);
    const hash = await checkImage(data, target, loader);
    const firmware = { fileName: file.name, data, target, sha: await sha256(data), hash };
    if (loader) {
      firmware.loaderHash = hash;
    } else if (installer) {
      // update package for the firmware loader
      firmware.loaderHash = await embeddedImageHash(data);
      if (!firmware.loaderHash) throw new Error('This firmware loader package does not hold a firmware loader image.');
    }
    return firmware;
  } catch (error) {
    // caused by a broken file
    if (error instanceof RangeError || error instanceof TypeError) {
      throw new Error('The file is damaged or incomplete.');
    }
    throw error;
  }
}

async function imageFromPackage(zip) {
  const entries = zipEntries(zip);
  if (!entries.has('manifest.json')) {
    throw new Error('This zip has no manifest.json, so it is not an update package.');
  }

  let manifest;
  try {
    manifest = JSON.parse(new TextDecoder().decode(await unzip(zip, entries.get('manifest.json'))));
  } catch {
    throw new Error('The manifest in this package cannot be read.');
  }

  const files = Array.isArray(manifest?.files) ? manifest.files : [];
  if (files.length !== 1 || Number(files[0].image_index ?? 0) !== 0) {
    throw new Error('Expected a package with exactly one application image.');
  }
  const { board, file } = files[0];
  let { soc } = files[0];
  // e.g. "cool_s/nrf52840"
  if (board) {
    const name = String(board).split('/')[0];
    const ofBoard = Object.values(LAYOUTS).find((layout) => layout.board === name)?.soc;
    if (!ofBoard) throw new Error(`This package is for "${board}", not for the Cool-S badge.`);
    if (soc && soc !== ofBoard) throw new Error(`This package names board "${board}" and SoC "${soc}", which do not match.`);
    soc = ofBoard;
  }
  if (soc && !Object.values(LAYOUTS).some((layout) => layout.soc === soc)) throw new Error(`This package is for a Cool-S badge with "${soc}", which this page does not know.`);
  if (!entries.has(file)) throw new Error('The package is missing its firmware image.');
  // update package for the firmware loader
  const installer = manifest.name === 'installer' || 'version_FW_LOADER' in files[0];
  // packages without an SoC are for rev1
  return { data: await unzip(zip, entries.get(file)), soc: soc ?? null, installer };
}

// Detects the layout from the header and reset vector. soc is null for a bare .bin, which does not name it.
function kindOfImage(data, soc) {
  const unknown = { target: soc, loader: false };
  if (data.length < 32) return unknown;
  const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
  const headerSize = view.getUint16(8, true);
  if (headerSize + 8 > data.length) return unknown;
  const entry = view.getUint32(headerSize + 4, true);
  // rev1's two layouts overlap, but only images of the large one name their address
  const address = view.getUint32(16, true) & FLAG_ROM_FIXED ? view.getUint32(4, true) : null;
  const within = (start, size) => entry >= start + headerSize && entry < start + size;
  for (const [target, layout] of Object.entries(LAYOUTS)) {
    const { slotStart, slotSize, loaderStart, loaderSize } = layout;
    if (headerSize !== layout.headerSize || (soc && soc !== layout.soc)) continue;
    if (loaderStart && address === loaderStart && within(loaderStart, loaderSize)) return { target, loader: true };
    if (target === 'nrf52840' && address !== null) continue;
    if (within(slotStart, slotSize)) return { target, loader: false };
  }
  return unknown;
}

function zipEntries(zip) {
  const view = new DataView(zip.buffer, zip.byteOffset, zip.byteLength);
  let end = zip.length - 22;
  while (end >= 0 && view.getUint32(end, true) !== 0x06054b50) end--;
  if (end < 0) throw new Error('The zip file is damaged.');

  const entries = new Map();
  let at = view.getUint32(end + 16, true);
  for (let i = view.getUint16(end + 10, true); i > 0; i--) {
    if (view.getUint32(at, true) !== 0x02014b50) throw new Error('The zip file is damaged.');
    const nameLength = view.getUint16(at + 28, true);
    entries.set(new TextDecoder().decode(zip.subarray(at + 46, at + 46 + nameLength)), {
      method: view.getUint16(at + 10, true),
      packed: view.getUint32(at + 20, true),
      size: view.getUint32(at + 24, true),
      offset: view.getUint32(at + 42, true),
    });
    at += 46 + nameLength + view.getUint16(at + 30, true) + view.getUint16(at + 32, true);
  }
  return entries;
}

async function unzip(zip, { method, packed, size, offset }) {
  if (size > MAX_FILE_SIZE) throw new Error('The zip file is damaged.');
  const view = new DataView(zip.buffer, zip.byteOffset + offset, 30);
  const start = offset + 30 + view.getUint16(26, true) + view.getUint16(28, true);
  const stored = zip.slice(start, start + packed);

  if (method === 0 && stored.length === size) return stored;
  if (method !== 8) throw new Error('The zip file is damaged or uses an unsupported compression.');

  const reader = new Blob([stored]).stream().pipeThrough(new DecompressionStream('deflate-raw')).getReader();
  const data = new Uint8Array(size);
  let at = 0;
  for (;;) {
    const { done, value } = await reader.read();
    if (done) break;
    data.set(value, at); // throws once the output outgrows the declared size
    at += value.length;
  }
  if (at !== size) throw new Error('The zip file is damaged.');
  return data;
}

// Returns the hash from the image's TLVs, null if the image is not valid.
async function imageHash(data) {
  if (data.length < 32) return null;
  const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
  if (view.getUint32(0, true) !== IMAGE_MAGIC) return null;
  const headerSize = view.getUint16(8, true);
  const hashedEnd = headerSize + view.getUint32(12, true) + view.getUint16(10, true);
  if (headerSize < 32 || hashedEnd + 4 > data.length) return null;
  if (view.getUint16(hashedEnd, true) !== TLV_INFO_MAGIC) return null;
  const tlvEnd = hashedEnd + view.getUint16(hashedEnd + 2, true);
  if (tlvEnd > data.length) return null;
  for (let at = hashedEnd + 4; at + 4 <= tlvEnd;) {
    const type = view.getUint16(at, true);
    const length = view.getUint16(at + 2, true);
    if (TLV_HASHES[type]) {
      const hash = data.slice(at + 4, at + 4 + length);
      const digest = new Uint8Array(await crypto.subtle.digest(TLV_HASHES[type], data.subarray(0, hashedEnd)));
      return toHex(hash) === toHex(digest) ? hash : null;
    }
    at += 4 + length;
  }
  return null;
}

// Returns the hash of the new firmware loader inside its installer. The image magic also appears in the
// installer's code, so each match is checked against its hash.
async function embeddedImageHash(data) {
  const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
  for (let at = 4; at + 32 <= data.length; at += 4) {
    if (view.getUint32(at, true) !== IMAGE_MAGIC) continue;
    const hash = await imageHash(data.subarray(at));
    if (hash) return hash;
  }
  return null;
}

async function checkImage(data, target, loader) {
  const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
  if (data.length < 32 || view.getUint32(0, true) !== IMAGE_MAGIC) {
    throw new Error('This is not a signed firmware image. Use the release .zip or a .signed.bin file.');
  }
  const layout = LAYOUTS[target];
  if (!layout) throw new Error('This image was built for a different device or flash layout.');
  const slotStart = loader ? layout.loaderStart : layout.slotStart;
  const slotSize = loader ? layout.loaderSize : layout.slotSize;
  const maxImageSize = loader ? slotSize : slotSize - layout.footer;
  if (data.length > maxImageSize) {
    throw new Error(`This image is ${data.length - maxImageSize} bytes too large for the update slot.`);
  }
  if (view.getUint32(16, true) & FLAGS_UNUSABLE) throw new Error('This image cannot boot on the badge.');

  const headerSize = view.getUint16(8, true);
  const hashedEnd = headerSize + view.getUint32(12, true) + view.getUint16(10, true);
  if (headerSize < 32 || headerSize + 8 > hashedEnd || hashedEnd + 4 > data.length) {
    throw new Error('The firmware image is incomplete.');
  }

  // the reset vector has to point into the application slot
  const entry = view.getUint32(headerSize + 4, true);
  if (entry < slotStart + headerSize || entry >= slotStart + slotSize) {
    throw new Error('This image was built for a different device or flash layout.');
  }

  const tlvEnd = hashedEnd + view.getUint16(hashedEnd + 2, true);
  if (view.getUint16(hashedEnd, true) !== TLV_INFO_MAGIC || tlvEnd > data.length) {
    throw new Error('The firmware image is incomplete.');
  }

  for (let at = hashedEnd + 4; at + 4 <= tlvEnd;) {
    const type = view.getUint16(at, true);
    const length = view.getUint16(at + 2, true);
    if (TLV_HASHES[type]) {
      const hash = data.slice(at + 4, at + 4 + length);
      const digest = new Uint8Array(await crypto.subtle.digest(TLV_HASHES[type], data.subarray(0, hashedEnd)));
      if (toHex(hash) !== toHex(digest)) {
        throw new Error('The firmware image is corrupted: its checksum does not match.');
      }
      return hash;
    }
    at += 4 + length;
  }
  throw new Error('The firmware image has no checksum.');
}
