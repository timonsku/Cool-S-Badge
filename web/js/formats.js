// Media file checks and storage size calculation

// rev1 has less memory for scripts
let smallBoard = false;
export function setScriptBoard(soc) {
  smallBoard = soc === 'nrf52840';
}

// limit has to match SCRIPT_MAX_SIZE in lua_anim.c or py_anim.c, a function if it depends on the board
function scriptFormat(label, extension, limit) {
  const maxSize = () => (typeof limit === 'function' ? limit() : limit);
  return {
    label,
    noun: 'script',
    mime: 'text/plain',
    extension,
    script: true,
    get maxSize() {
      return maxSize();
    },
    // the badge refuses bytecode
    inspect(data) {
      if (!data.length || data.length > maxSize() || data[0] === 0x1b || data.includes(0)) return null;
      try {
        const text = new TextDecoder('utf-8', { fatal: true }).decode(data);
        return { text, lines: text.split(/\r?\n/).length };
      } catch {
        return null;
      }
    },
  };
}

export const FORMATS = {
  gif: {
    label: 'GIF',
    noun: 'image',
    mime: 'image/gif',
    extension: /\.gif$/i,
    inspect(data) {
      if (data.length < 14 || !['GIF87a', 'GIF89a'].includes(String.fromCharCode(...data.subarray(0, 6)))) {
        return null;
      }
      const view = new DataView(data.buffer, data.byteOffset);
      return { width: view.getUint16(6, true), height: view.getUint16(8, true) };
    },
  },
  png: {
    label: 'PNG',
    noun: 'image',
    mime: 'image/png',
    extension: /\.png$/i,
    inspect(data) {
      const signature = [0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a];
      if (data.length < 33 || signature.some((b, i) => data[i] !== b)) return null;
      const view = new DataView(data.buffer, data.byteOffset);
      return { width: view.getUint32(16), height: view.getUint32(20) };
    },
  },
  lua: scriptFormat('Lua', /\.lua$/i, 12 * 1024),
  // rev2 and rev1's large firmware
  py: scriptFormat('Python', /\.py$/i, () => (smallBoard ? 16 : 96) * 1024),
};

// default files in the root, up to v0.9
export const DEFAULTS = ['default.gif', 'default.png', 'default.lua'];

// the firmware limits the whole path to 64 bytes
const MAX_NAME = 32;

export function deviceName(original, dir) {
  const suffix = `.${dir}`;
  const stem = original
    .replace(FORMATS[dir].extension, '')
    .normalize('NFKD')
    .replace(/\p{M}/gu, '')
    .replace(/[^A-Za-z0-9_-]+/g, '_')
    .replace(/^_+|_+$/g, '')
    .slice(0, MAX_NAME - suffix.length);
  return `${stem || 'image'}${suffix}`;
}

export function uniqueName(name, taken) {
  const dot = name.lastIndexOf('.');
  let result = name;
  for (let n = 2; taken.has(result); n++) {
    const suffix = `-${n}${name.slice(dot)}`;
    result = name.slice(0, Math.min(dot, MAX_NAME - suffix.length)) + suffix;
  }
  return result;
}

// Smaller files are stored inside the directory's metadata, larger ones in blocks where
// block n also holds ctz(n) + 1 pointers.
const INLINE_MAX = 64;

export function blocksFor(size, blockSize) {
  if (size <= INLINE_MAX) return 0;
  let blocks = 1;
  let capacity = blockSize;
  while (capacity < size) {
    const trailingZeros = 31 - Math.clz32(blocks & -blocks);
    capacity += blockSize - 4 * (trailingZeros + 1);
    blocks++;
  }
  return blocks;
}

export function formatBytes(bytes) {
  if (bytes < 1024) return `${bytes} B`;
  return `${Number((bytes / 1024).toFixed(1))} KB`;
}
