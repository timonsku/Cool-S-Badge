// Badge geometry in millimetres, taken from hardware/PCB/Cool-S-Budget.brd.
// The front of the badge is the PCB's top view, worn the way the PCB file shows it. That file
// has y pointing up, the screen down, so y is mirrored within the board's 0.47–132.89 mm.
// (Up to Dec 2026 the model was drawn turned by 180°: as the S looks the same either way,
// that only showed as every LED lighting up opposite where it was painted.)

const PCB_WIDTH = 1.21 + 48.07;
const PCB_HEIGHT = 0.47 + 132.89;
const toScreen = ([x, y]) => [x, PCB_HEIGHT - y];
// The outlines below were traced in the old, turned coordinates: turn each point back.
const turnPath = (path) => path.replace(/(-?\d*\.?\d+) (-?\d*\.?\d+)/g,
  (_, x, y) => `${(PCB_WIDTH - x).toFixed(2)} ${(PCB_HEIGHT - y).toFixed(2)}`);

// LED centres in chain order. The data line enters at U32, so U32 is pixel 0
// and U3 is pixel 29, matching the order the firmware reads image pixels in.
export const LEDS = [
  [36, 75.5], [36, 82], [36, 88.5], [36, 94.5], [36, 100.5], [34, 107], [30.5, 113], // U32–U26
  [25, 119], [19.8, 113], [16.5, 107], [14.5, 101], [14.5, 94.5], [14.5, 88.5], // U25–U20
  [14.5, 82], [17, 75], [23, 69], [29, 63], [36.7, 56.7], [37, 49], [37, 43], // U19–U13
  [37, 36], [36.82, 29.36], [31.66, 22.55], [25.66, 16.9], [20.26, 22.45], // U12–U8
  [15.45, 29.17], [15, 36], [15, 43], [15, 50], [15, 56], // U7–U3
].map(toScreen);

export const LED_COUNT = LEDS.length;

// The Cool S line art the board was designed from, hardware/PCB/Cool_S.svg.
// The board outline is that file's outer edge, imported at 0.013275 mm per unit and
// moved by (-26, 0.25) mm, then turned by 180°, gives these coordinates; turnPath undoes the turn.
// OUTER is the outer edge, INNER the inside of the lines, so the lines are what lies between.
export const OUTER = turnPath(
  'M25.68 131.50C26.27 130.68 28.74 127.17 31.18 123.71C37.58 114.65 40.79 110.09 44.65 104.62L48.07 99.79L48.07 87.57' +
  'C48.07 75.49 48.07 75.36 47.80 75.15C46.92 74.42 36.15 64.42 36.16 64.34' +
  'C36.19 64.26 38.53 62.05 45.84 55.22L48.05 53.15L48.07 43.30L48.07 33.45L42.60 25.71' +
  'C39.60 21.45 36.44 16.99 35.59 15.78C34.74 14.57 32.02 10.72 29.55 7.22' +
  'C27.08 3.71 24.95 0.71 24.83 0.56C24.61 0.28 24.56 0.34 21.50 4.67' +
  'C19.80 7.10 17.77 9.98 16.99 11.07C16.22 12.17 12.34 17.64 8.39 23.24L1.21 33.42' +
  'L1.21 45.09L1.21 56.76L6.45 61.65C9.33 64.33 11.69 66.57 11.69 66.62' +
  'C11.69 66.68 9.34 68.92 6.46 71.62L1.22 76.51L1.22 88.17L1.21 99.83L8.39 110.01' +
  'C12.34 115.61 16.27 121.17 17.14 122.38C17.99 123.59 19.10 125.17 19.62 125.90' +
  'C21.13 128.06 24.46 132.79 24.56 132.89C24.60 132.95 25.11 132.31 25.68 131.50Z'
);
export const INNER = turnPath(
  'M23.80 128.39C23.35 127.74 18.53 120.92 13.09 113.22L3.21 99.22L3.21 88.26L3.21 77.31L7.52 73.26' +
  'C9.90 71.03 12.16 68.93 12.53 68.60L13.22 67.99L18.20 72.64L23.18 77.28L23.24 88.21' +
  'C23.31 98.70 23.32 99.14 23.56 99.40C23.91 99.79 24.70 99.79 25.05 99.40' +
  'C25.29 99.14 25.30 98.72 25.34 87.88L25.37 76.65L19.23 70.94C15.86 67.81 12.05 64.25 10.78 63.04' +
  'C9.49 61.83 7.26 59.75 5.81 58.41L3.20 55.97L3.20 45.00L3.21 34.03L13.90 18.90' +
  'C19.76 10.58 24.60 3.77 24.62 3.77C24.65 3.77 27.29 7.47 30.49 12.00' +
  'C33.68 16.53 36.84 21.01 37.51 21.95C38.18 22.91 40.17 25.71 41.91 28.19' +
  'C43.66 30.68 45.32 33.01 45.58 33.38L46.07 34.06L46.07 43.21L46.07 52.35L40.41 57.66' +
  'C37.30 60.58 34.70 62.97 34.63 62.97C34.53 62.97 33.37 61.94 28.62 57.60' +
  'C27.30 56.39 25.88 55.10 25.46 54.72L24.70 54.03L24.66 43.09C24.64 31.29 24.66 31.84 23.95 31.57' +
  'C23.57 31.43 22.88 31.66 22.71 31.98C22.63 32.14 22.58 36.40 22.58 43.50L22.58 54.78L23.07 55.22' +
  'C23.35 55.46 25.49 57.40 27.82 59.52C30.16 61.65 34.51 65.63 37.51 68.35' +
  'C40.50 71.09 43.66 73.97 44.51 74.76L46.07 76.21L46.07 87.69L46.07 99.18L45.58 99.87' +
  'C45.32 100.24 43.69 102.55 41.96 104.99C40.23 107.43 38.61 109.74 38.35 110.10' +
  'C36.48 112.74 26.11 127.44 25.18 128.79C24.89 129.20 24.65 129.55 24.64 129.55C24.64 129.55 24.25 129.03 23.80 128.39' +
  'Z'
);

// Side buttons, at PCB y 87.5 and 43.4.
export const BUTTONS = [[1.2, 87.5], [48.07, 87.5], [1.2, 43.4], [48.07, 43.4]].map(toScreen);

// What the drawing covers, with a margin for the buttons.
export const VIEW = { x: -2, y: -1, width: 52.3, height: 135.4 };
