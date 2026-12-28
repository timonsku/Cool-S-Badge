// What the Code tab knows about each script language, by media folder

const words = (text) => new Set(text.split(' '));

const REFERENCE = 'https://github.com/timonsku/Cool-S-Badge/blob/main/docs/';
const COLORS = 'BLACK WHITE RED GREEN BLUE YELLOW CYAN MAGENTA ORANGE PURPLE PINK';
const NUMBER = /(?<number>0[xX][0-9a-fA-F]+|\d+\.?\d*(?:[eE][+-]?\d+)?|\.\d+(?:[eE][+-]?\d+)?)/;
const WORD = /(?<word>[A-Za-z_]\w*)/;
const tokens = (...parts) => new RegExp(parts.map(({ source }) => source).join('|'), 'g');

const lua = {
  reference: `${REFERENCE}LUA.md`,
  indent: '  ',
  keywords: words('and break do else elseif end false for function goto if in local nil not or repeat ' +
    'return then true until while'),
  builtins: words('led rgb hsv mix dim split sleep now millis wave tri clamp lerp frame fps math table ' +
    'print pairs ipairs tostring tonumber type select error assert pcall next rawget rawset setmetatable ' +
    `getmetatable collectgarbage ${COLORS}`),
  token: tokens(
    /(?<comment>--\[(?<level>=*)\[[\s\S]*?(?:\]\k<level>\]|$)|--[^\n]*)/,
    /(?<string>\[(?<depth>=*)\[[\s\S]*?(?:\]\k<depth>\]|$)|"(?:\\[\s\S]|[^"\\\n])*"?|'(?:\\[\s\S]|[^'\\\n])*'?)/,
    NUMBER,
    WORD,
  ),
  // whether the line after this one is indented further
  opens(line) {
    const code = line.replace(/--.*$/, '');
    // not if the block is closed on the same line
    return /(\b(then|do|else|repeat)|\bfunction\b.*\)|[{(])\s*$/.test(code) && !/\bend\b[\s)}]*$/.test(code);
  },
  closes: () => false,
  starter: `-- Called 50 times a second, t is the time in seconds.
-- See the script reference for everything a script can use.

function frame(t)
  for i = 1, led.count do
    led.set(i, hsv(i / led.count - t * 0.2))
  end
end
`,
  // files in web/examples, only shown for badges that have what they need
  examples: [
    ['rainbow.lua', 'Rainbow along the chain'],
    ['buttons.lua', 'Buttons Hello World'],
    ['double_click.lua', 'Double click a button to change colour'],
    ['pride.lua', 'Pride flags in a figure 8'],
    ['rainbow_scroll.lua', 'Rainbow scrolling down the S'],
    ['breathe.lua', 'Breathing colour'],
    ['comet.lua', 'Comet with a tail'],
    ['sparkle.lua', 'Sparkles'],
    ['scan.lua', 'Bar sweeping up and down'],
    ['fire.lua', 'Fire'],
    ['snake.lua', 'Snake, top buttons set its speed'],
    ['tilt_rainbow.lua', 'Rainbow that rolls as you tilt', { accel: true }],
    ['taps.lua', 'Taps, turns, jolts and falls', { accel: true }],
    ['sound.lua', 'Sound meter, felt through the accelerometer', { accel: true }],
  ],
};

const py = {
  reference: `${REFERENCE}PYTHON.md`,
  indent: '    ',
  keywords: words('False None True and as assert async await break class continue def del elif else except ' +
    'finally for from global if import in is lambda nonlocal not or pass raise return try while with yield'),
  builtins: words('led rgb hsv mix dim split sleep now millis wave tri clamp lerp accel sound beat_phase badges share ' +
    'frame input motion beat nearby receive fps math random time machine print len range enumerate zip map filter sorted reversed ' +
    'sum min max abs round divmod pow int float str bool bytes bytearray list dict set tuple isinstance type hasattr getattr setattr ' +
    `any all iter next chr ord hex bin repr super self Exception ${COLORS}`),
  token: tokens(
    /(?<comment>#[^\n]*)/,
    /(?<string>(?:[rRbBfFuU]{1,2}(?=["']))?(?:"""[\s\S]*?(?:"""|$)|'''[\s\S]*?(?:'''|$)|"(?:\\[\s\S]|[^"\\\n])*"?|'(?:\\[\s\S]|[^'\\\n])*'?))/,
    NUMBER,
    WORD,
  ),
  opens: (line) => /[:([{]\s*$/.test(line.replace(/#.*$/, '')),
  // whether the line after this one is indented less
  closes: (line) => /^\s*(return|pass|break|continue|raise)\b/.test(line),
  starter: `# Called 50 times a second, t is the time in seconds.
# See the script reference for everything a script can use.

def frame(t):
    for i in range(led.count):
        led[i] = hsv(i / led.count - t * 0.2)
`,
  examples: [
    ['rainbow.py', 'Rainbow along the chain'],
    ['buttons.py', 'Buttons Hello World'],
    ['double_click.py', 'Double click a button to change colour'],
    ['cool_chaos.py', 'Cool Chaos, pulses with nearby badges', { chaosComm: true }],
    ['proximity.py', 'Minimal proximity sample', { chaosComm: true }],
    ['boop.py', 'Boop (Send and receive messages)', { chaosComm: true }],
    ['color_throw.py', 'Throw colours at nearby badges (Script sending sample)', { chaosComm: true }],
    ['pass_it_on.py', 'Comet that you pass on to nearby badges', { chaosComm: true }],
    ['tilt_rainbow.py', 'Rainbow that rolls as you tilt', { accel: true }],
    ['taps.py', 'Taps, turns, jolts and falls', { accel: true }],
    ['sound.py', 'Sound meter, felt through the accelerometer', { accel: true }],
    ['beat.py', 'Pulses to the beat of music', { accel: true }],
    ['pride.py', 'Pride flags in a figure 8'],
    ['rainbow_scroll.py', 'Rainbow scrolling down the S'],
    ['breathe.py', 'Breathing colour'],
    ['comet.py', 'Comet with a tail'],
    ['sparkle.py', 'Sparkles'],
    ['scan.py', 'Bar sweeping up and down'],
    ['fire.py', 'Fire'],
    ['snake.py', 'Snake, top buttons set its speed'],
    ['i2c_scan.py', 'Find I2C devices on the STEMMA QT connector', { accel: true }],
  ],
};

// in the order of the Open menu
export const LANGUAGES = { py, lua };
