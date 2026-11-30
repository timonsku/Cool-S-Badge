// Turns pictures larger than the badge into one row of LED_COUNT pixels, by cropping or scaling down.
// Pixels are 0xRRGGBB numbers, transparency is shown as black like on the badge.

import { LED_COUNT } from './badge-layout.js';

// A tiny file can declare a huge canvas: refuse what would take seconds and hundreds of MB.
const MAX_PIXELS = 16 * 1024 * 1024;
const MAX_WORK = 256 * 1024 * 1024; // pixels over all GIF frames

export const tooLarge = ({ width, height }) => width > LED_COUNT || height > 1;

// sRGB <-> linear light, so averaging red and green gives a bright yellow, not a dark one
const LINEAR = Float32Array.from({ length: 256 }, (_, v) => {
  const c = v / 255;
  return c <= 0.04045 ? c / 12.92 : ((c + 0.055) / 1.055) ** 2.4;
});

function toSrgb(linear) {
  const c = linear <= 0.0031308 ? linear * 12.92 : 1.055 * linear ** (1 / 2.4) - 0.055;
  return Math.max(0, Math.min(255, Math.round(c * 255)));
}

// Over black, as the badge shows it.
function pixelAt(rgba, i) {
  const a = rgba[i + 3];
  if (a === 255) return (rgba[i] << 16) | (rgba[i + 1] << 8) | rgba[i + 2];
  const f = a / 255;
  return (toSrgb(LINEAR[rgba[i]] * f) << 16) | (toSrgb(LINEAR[rgba[i + 1]] * f) << 8) | toSrgb(LINEAR[rgba[i + 2]] * f);
}

// What the badge shows of a large picture: the first LED_COUNT pixels, of a PNG row by row,
// of a GIF from its first row only.
function crop(rgba, width, height, folder = 'png') {
  const count = Math.min(LED_COUNT, folder === 'gif' ? width : width * height);
  return Array.from({ length: count }, (_, i) => pixelAt(rgba, i * 4));
}

// Each column's share of the LEDs it covers, worked out once per picture.
function scaler(width, height) {
  const spans = [];
  for (let x = 0; x < width; x++) {
    const from = (x * LED_COUNT) / width;
    const to = ((x + 1) * LED_COUNT) / width;
    for (let led = Math.floor(from); led < to && led < LED_COUNT; led++) {
      const weight = Math.min(to, led + 1) - Math.max(from, led);
      if (weight > 1e-9) spans.push(x, led, weight);
    }
  }
  const columns = new Float32Array(width * 3);
  const sums = new Float32Array(LED_COUNT * 3);
  // every LED is covered by source columns adding up to one LED's width, times the rows
  const total = height;

  return (rgba) => {
    columns.fill(0);
    for (let y = 0, i = 0; y < height; y++) {
      for (let x = 0; x < width; x++, i += 4) {
        const f = rgba[i + 3] / 255;
        if (!f) continue;
        columns[x * 3] += LINEAR[rgba[i]] * f;
        columns[x * 3 + 1] += LINEAR[rgba[i + 1]] * f;
        columns[x * 3 + 2] += LINEAR[rgba[i + 2]] * f;
      }
    }
    sums.fill(0);
    for (let s = 0; s < spans.length; s += 3) {
      const x = spans[s] * 3;
      const led = spans[s + 1] * 3;
      const weight = spans[s + 2];
      sums[led] += columns[x] * weight;
      sums[led + 1] += columns[x + 1] * weight;
      sums[led + 2] += columns[x + 2] * weight;
    }
    return Array.from({ length: LED_COUNT }, (_, led) =>
      (toSrgb(sums[led * 3] / total) << 16) | (toSrgb(sums[led * 3 + 1] / total) << 8) | toSrgb(sums[led * 3 + 2] / total));
  };
}

// PNG: the browser decodes it.

async function pngPixels(data) {
  const bitmap = await createImageBitmap(new Blob([data], { type: 'image/png' }), {
    premultiplyAlpha: 'none',
    colorSpaceConversion: 'none',
  });
  try {
    const canvas = document.createElement('canvas');
    canvas.width = bitmap.width;
    canvas.height = bitmap.height;
    const context = canvas.getContext('2d', { willReadFrequently: true });
    context.drawImage(bitmap, 0, 0);
    return context.getImageData(0, 0, bitmap.width, bitmap.height).data;
  } finally {
    bitmap.close();
  }
}

// GIF: decoded here, browsers only show GIFs and the WebCodecs decoder is missing on iOS.

function lzwDecode(minCodeSize, data, pixelCount) {
  const out = new Uint8Array(pixelCount);
  const clear = 1 << minCodeSize;
  const end = clear + 1;
  const prefix = new Int16Array(4096);
  const suffix = new Uint8Array(4096);
  const first = new Uint8Array(4096);
  const length = new Uint16Array(4096);
  for (let i = 0; i < clear; i++) {
    prefix[i] = -1;
    suffix[i] = i;
    first[i] = i;
    length[i] = 1;
  }
  let codeSize = minCodeSize + 1;
  let next = end + 1;
  let previous = -1;
  let pos = 0;
  let buffer = 0;
  let bits = 0;

  const write = (code) => {
    const n = length[code];
    for (let i = pos + n - 1, c = code; i >= pos; i--, c = prefix[c]) {
      if (i < pixelCount) out[i] = suffix[c];
    }
    pos += n;
  };

  for (const byte of data) {
    buffer |= byte << bits;
    bits += 8;
    while (bits >= codeSize) {
      const code = buffer & ((1 << codeSize) - 1);
      buffer >>>= codeSize;
      bits -= codeSize;
      if (code === clear) {
        codeSize = minCodeSize + 1;
        next = end + 1;
        previous = -1;
        continue;
      }
      if (code === end || pos >= pixelCount) return out;
      if (previous === -1) {
        if (code >= clear) return out; // broken stream: keep what was decoded
        write(code);
        previous = code;
        continue;
      }
      if (code > next) return out;
      if (next < 4096) {
        prefix[next] = previous;
        suffix[next] = code < next ? first[code] : first[previous];
        first[next] = first[previous];
        length[next] = length[previous] + 1;
        next++;
        if (next === 1 << codeSize && codeSize < 12) codeSize++;
      }
      write(code);
      previous = code;
    }
  }
  return out;
}

// Calls onFrame(rgba, delay) with the whole composed picture after each frame, delay in centiseconds.
function gifFrames(data, onFrame) {
  let pos = 6;
  const u8 = () => data[pos++];
  const u16 = () => data[pos++] | (data[pos++] << 8);
  const table = (size) => {
    const colors = data.subarray(pos, pos + size * 3);
    pos += size * 3;
    return colors;
  };
  const subBlocks = () => {
    const parts = [];
    for (let size = u8(); size; size = u8()) {
      parts.push(data.subarray(pos, pos + size));
      pos += size;
    }
    const joined = new Uint8Array(parts.reduce((sum, part) => sum + part.length, 0));
    let at = 0;
    for (const part of parts) {
      joined.set(part, at);
      at += part.length;
    }
    return joined;
  };

  const width = u16();
  const height = u16();
  const flags = u8();
  pos += 2; // background colour and aspect ratio
  const global = flags & 0x80 ? table(2 << (flags & 7)) : null;
  const canvas = new Uint8Array(width * height * 4);
  let control = { disposal: 0, transparent: -1, delay: 0 };
  let frames = 0;

  while (pos < data.length) {
    const block = u8();
    if (block === 0x3b) break;
    if (block === 0x21) {
      const label = u8();
      const body = subBlocks();
      if (label === 0xf9 && body.length >= 4) {
        control = {
          disposal: (body[0] >> 2) & 7,
          transparent: body[0] & 1 ? body[3] : -1,
          delay: body[1] | (body[2] << 8),
        };
      }
      continue;
    }
    if (block !== 0x2c) break; // not a GIF block: stop at what was read

    const left = u16();
    const top = u16();
    const w = u16();
    const h = u16();
    const imageFlags = u8();
    const colors = imageFlags & 0x80 ? table(2 << (imageFlags & 7)) : global;
    const minCodeSize = u8();
    const indices = lzwDecode(Math.min(minCodeSize, 11), subBlocks(), w * h);
    const saved = control.disposal === 3 ? canvas.slice() : null;

    // interlaced rows come in four passes
    const rows = [];
    if (imageFlags & 0x40) {
      for (const [start, step] of [[0, 8], [4, 8], [2, 4], [1, 2]]) {
        for (let y = start; y < h; y += step) rows.push(y);
      }
    } else {
      for (let y = 0; y < h; y++) rows.push(y);
    }
    if (colors) {
      rows.forEach((y, row) => {
        const cy = top + y;
        if (cy >= height) return;
        for (let x = 0; x < w; x++) {
          const cx = left + x;
          const index = indices[row * w + x];
          if (cx >= width || index === control.transparent || index * 3 + 2 >= colors.length) continue;
          const at = (cy * width + cx) * 4;
          canvas[at] = colors[index * 3];
          canvas[at + 1] = colors[index * 3 + 1];
          canvas[at + 2] = colors[index * 3 + 2];
          canvas[at + 3] = 255;
        }
      });
    }

    onFrame(canvas, control.delay);
    frames++;

    if (control.disposal === 2) {
      for (let y = top; y < Math.min(top + h, height); y++) {
        canvas.fill(0, (y * width + left) * 4, (y * width + Math.min(left + w, width)) * 4);
      }
    } else if (saved) {
      canvas.set(saved);
    }
    control = { disposal: 0, transparent: -1, delay: 0 };
  }
  return frames;
}

/*
 * What the badge shows of a picture, frame by frame: { frames: [[pixel, ...], ...], delays }, each frame
 * LED_COUNT pixels, black where the picture has none. size is { width, height } from the file's header.
 */
export async function badgeFrames(data, folder, { width, height }) {
  if (!width || !height || width * height > MAX_PIXELS) throw new Error('The picture is too large to open.');
  const pad = (pixels) => [...pixels, ...new Array(LED_COUNT - pixels.length).fill(0)];
  if (folder === 'png') return { frames: [pad(crop(await pngPixels(data), width, height))], delays: [0] };
  const result = { frames: [], delays: [] };
  let work = 0;
  gifFrames(data, (rgba, delay) => {
    work += width * height;
    if (work > MAX_WORK) throw new Error('The animation is too large to open.');
    result.frames.push(pad(crop(rgba, width, height, folder)));
    result.delays.push(delay);
  });
  if (!result.frames.length) throw new Error('The GIF has no pictures.');
  return result;
}

/*
 * Both ways of fitting a picture: { crop, scale }, each { frames: [[pixel, ...], ...], delays }.
 * size is { width, height } from the file's header. Throws if the picture cannot be read.
 */
export async function fitImage(data, folder, { width, height }) {
  if (!width || !height || width * height > MAX_PIXELS) {
    throw new Error(`${width} × ${height} pixels is too large to shrink in the browser.`);
  }
  const scale = scaler(width, height);
  const result = { crop: { frames: [], delays: [] }, scale: { frames: [], delays: [] } };
  let work = 0;
  const add = (rgba, delay) => {
    work += width * height;
    if (work > MAX_WORK) throw new Error('The animation has too many large frames to shrink in the browser.');
    result.crop.frames.push(crop(rgba, width, height, folder));
    result.scale.frames.push(scale(rgba));
    result.crop.delays.push(delay);
    result.scale.delays.push(delay);
  };

  if (folder === 'png') {
    add(await pngPixels(data), 0);
  } else {
    if (!gifFrames(data, add)) throw new Error('The GIF has no pictures.');
  }
  return result;
}
