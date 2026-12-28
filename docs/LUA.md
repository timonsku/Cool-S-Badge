# Lua scripts for LED animations


Firmware v0.7 and newer supports LED animations written in [Lua](https://www.lua.org/manual/5.4/) (version 5.5).
A script is a plain `.lua` text file of at most 12 KB.

Write it in the web UI's Code tab and press "Upload and run" (Ctrl+S): the badge starts it immediately, the editor
shows any error together with its line. Scripts are kept in the `lua` folder on the badge. The bottom buttons step
through them after the pictures and GIFs. Holding the bottom two for 3 seconds makes the running script the file the
badge starts with, as does "Make default" in the web UI's Media tab. From firmware v0.10 the top buttons are the
script's, see [Buttons](#buttons).

Ready-made scripts are in [web/examples](../web/examples), and in the editor's Open menu.

## **Two ways to write a script**

Define `frame`
---
The badge calls `frame(t, dt)` 50 times a second and shows the LEDs after each call. `t` is the
time in seconds since the script started, `dt` the seconds since the previous frame. Set the global `fps` to change
the rate (1 to 100).

```lua
fps = 30

function frame(t, dt)
  led.fill(hsv(t / 10))   -- the whole badge goes once round the colour wheel every 10 seconds
end
```

Write your own loop
---
Draw, call `led.show()`, and `sleep()` between frames. Code at the top of a script runs once,
so this is also where `frame` scripts set things up.

```lua
local i = 1
while true do
  led.clear()
  led.set(i, RED)
  led.show()
  i = i + 1
  sleep(50)
end
```

A script that returns without defining `frame` leaves its last `led.show()` on the LEDs.

## LEDs

The badge has `led.count` (30) LEDs, numbered from 1 in the order the data line runs through them. Numbers wrap
around: `0` is the last LED and `led.count + 1` the first, which makes chases simple.

| Function | What it does |
| --- | --- |
| `led.set(i, color)` or `led.set(i, r, g, b)` | Sets LED `i`. |
| `led.add(i, color)` | Adds to what LED `i` already has, clipped at full brightness. |
| `led.get(i)` | The colour of LED `i`. |
| `led.fill(color)` | Sets every LED. |
| `led.clear()` | Turns every LED off. |
| `led.fade(f)` | Multiplies every LED by `f`: `0.8` each frame leaves a short trail. |
| `led.rotate(n)` | Moves every colour `n` LEDs along the chain (default 1, negative goes back). |
| `led.show()` | Shows what was drawn. Not needed with `frame`. Drawing continues on the same picture. |
| `led.x[i]`, `led.y[i]` | Where LED `i` is, from 0 to 1: `x` from left to right, `y` from top to bottom, as the badge is worn. |

Use `led.x` and `led.y` for effects that follow the shape instead of the chain, for example a bar moving down the badge
or a rainbow scrolling across it. See `scan.lua` and `rainbow_scroll.lua`.

Brightness and gamma correction are applied by the badge, so scripts use the full 0 to 255 range. The brightness
setting from the iPixel app applies to scripts as well.

## Colours

A colour is a number `0xRRGGBB`, like `0xff8000` for orange. These are predefined: `BLACK`, `WHITE`, `RED`, `GREEN`,
`BLUE`, `YELLOW`, `CYAN`, `MAGENTA`, `ORANGE`, `PURPLE`, `PINK`.

| Function | What it returns |
| --- | --- |
| `rgb(r, g, b)` | A colour from red, green and blue, each 0 to 255. |
| `hsv(h, s, v)` | A colour from hue, saturation and brightness. `h` goes round the colour wheel once from 0 to 1 and wraps around, `s` and `v` are 0 to 1 and default to 1. |
| `mix(a, b, t)` | From colour `a` at `t = 0` to colour `b` at `t = 1`. |
| `dim(color, f)` | The colour with every channel times `f`. |
| `split(color)` | Its red, green and blue: `local r, g, b = split(led.get(1))`. |

## Time and shapes

| Function | What it does |
| --- | --- |
| `sleep(ms)` | Waits `ms` milliseconds. |
| `now()` | Seconds since the script started. |
| `millis()` | Milliseconds since the script started. |
| `wave(x)` | A smooth wave from 0 up to 1 and back to 0 as `x` goes from 0 to 1, repeating. `wave(t / 4)` breathes every 4 seconds. |
| `tri(x)` | The same in straight lines. |
| `clamp(x, lo, hi)` | `x` limited to `lo`..`hi`, which default to 0 and 1. |
| `lerp(a, b, t)` | From `a` at `t = 0` to `b` at `t = 1`. |

## Buttons

Firmware v0.10 and newer hands the top two buttons to the script. Define `input(button, pressed, seconds)` and the
badge calls it each time one is pressed (`pressed` is `true`) or let go (`false`). `button` is `'left'` or `'right'`.
`seconds` is how long that button was up before this press, or held down before this release: tell a long press from
a short one, or a double press from two single ones. Before the first press it counts from the script's start.
Scripts without `input` work as before, the presses are dropped.

```lua
function input(button, pressed, seconds)
  if not pressed and seconds > 1 then
    -- let go after holding it for more than a second
  end
end
```

`input` runs as soon as the press happens, not at the next `frame`: between frames, and while the script waits in
`sleep()`. A script with its own loop therefore has to `sleep()` now and then to get presses. To pass a decision on
to `frame`, set a variable declared at the top of the script:

```lua
speed = 1                 -- shared by input() and frame()

function input(button, pressed)
  if not pressed then return end
  if button == 'right' then speed = speed * 2 else speed = speed / 2 end
end

function frame(t, dt)
  -- ... uses speed
end
```

Pressing both top buttons together still shows the battery, and holding them turns the badge off; the script gets
those presses too. See `snake.lua`, whose top buttons set its speed.

## Motion

| Function | What it does |
| --- | --- |
| `accel()` | The acceleration in g along the badge's x, y and z axes, gravity included, as in `local x, y, z = accel()`. As the badge is worn, x points right, y up and z out of the front. Hanging upright y is about 1, lying face up z is about 1. It returns `nil` on a badge without an accelerometer (rev1), so check it with `local x = accel(); if x then ... end`. |

The accelerometer also notices taps, falls and turns by itself. Define `motion(event, detail)` and the badge calls it
for each one, like `input()` for the buttons. It runs between frames and during `sleep()` as well.

| `event` | `detail` | When |
| --- | --- | --- |
| `'tap'` | `'x'`, `'y'` or `'z'` | The badge was tapped. The axis is the direction of the tap, `'z'` is a tap on the front or back. |
| `'double_tap'` | `'x'`, `'y'` or `'z'` | A second tap within about half a second. The first one also came as `'tap'`. |
| `'orientation'` | `'top'`, `'bottom'`, `'left'`, `'right'`, `'front'` or `'back'` | Another side of the badge faces up: `'top'` hanging upright, `'bottom'` upside down, `'front'` lying face up, `'back'` face down. |
| `'jolt'` | | The acceleration changed suddenly: a bump, a step, a shake. At most 5 a second. |
| `'still'` | | No jolt for about 5 seconds. |
| `'moving'` | | The first jolt after `'still'`. |
| `'freefall'` | | The badge is falling. |

How hard a tap has to be, how far the badge has to turn and the other thresholds are under Advanced in the web
UI's Settings tab, once "Show advanced settings" is on.

When a script starts, `motion()` first gets the current `'orientation'` and `'moving'` or `'still'`. On rev1, which has
no accelerometer, it is never called.

```lua
local flash = 0

function motion(event, detail)
  if event == 'tap' then flash = 1 end
end

function frame(t, dt)
  led.fill(dim(WHITE, flash))   -- every tap flashes the badge white
  flash = flash * 0.9
end
```

The accelerometer can also feel sound, as long as it is loud enough to shake the badge a little: bass from a
speaker nearby, or music through a table the badge lies on. Voices and quiet music are lost in the sensor's noise.

| Function | What it does |
| --- | --- |
| `sound()` | How much the badge shakes above 30 Hz, in mg (thousandths of g) RMS since the last call, or `nil` without an accelerometer. With nothing playing it reads a few mg of sensor noise, so compare against what it reads in quiet. |

The first call starts listening, which goes on until the script ends. While listening the accelerometer measures 1600
times a second instead of 400, so it uses a little more power, and taps need to be a bit crisper: the longest tap and
the quiet time after one can only be a quarter as long.

See `tilt_rainbow.lua`, whose diagonal rainbow rolls downhill as the badge is tilted, `taps.lua` and `sound.lua`, a
meter that prints the quiet level and the loudest it felt to the USB console every second. The editor's Open menu
lists them only while a rev2 badge is connected.

## Lua functions

The base library, `math` (including `math.random`) and `table` are available. Left out to fit the limited flash: `string`, `io`, `os`, `coroutine`, `utf8`, `debug`, `require`, `load`,
`loadfile`, `dofile` and `xpcall`. Numbers are 32-bit: integers up to about 2 billion and single-precision floats.
`print` writes to the USB console.

## Limits

- A script gets 40 KB of memory. The examples use about 17 KB.
- Nesting is limited to 32 levels of function calls from C and of parentheses or blocks in the source.
- Scripts run when nothing else needs the processor, so Bluetooth, the buttons and uploads keep working while a script
  loops without a break. Switching mode, uploading or live drawing stops the script.

## Debugging

Every other LED turns red when a script fails. The error, with the file name and line, is logged on the badge's USB serial console.
