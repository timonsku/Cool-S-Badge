# Python scripts for LED animations

Rev2 badges and rev1 badges with the large firmware, from firmware newer than v0.12, also run animations written in Python, next to the [Lua scripts](LUA.md)
that work on every badge. The badge runs [MicroPython](https://docs.micropython.org/en/v1.29.0/) 1.29.
A script is a plain `.py` text file of at most 96 KB on rev2 and 16 KB on rev1.

Write it in the web UI's Code tab (Open, then "New Python script") and press "Upload and run" (Ctrl+S). The badge
starts it immediately and the editor shows any error together with its line. Scripts are kept in the `py` folder on the
badge. The bottom buttons step through them after the Lua scripts, and "Make default" works as for any other file.

Ready-made scripts are in [web/examples](../web/examples), and in the editor's Open menu.

## Two ways to write a script

Define `frame`
---
The badge calls `frame(t, dt)` 50 times a second and shows the LEDs after each call. `t` is the time in seconds since
the script started, `dt` the seconds since the previous frame. Leave out the ones you don't need, `def frame():` works
too. Set the global `fps` to change the rate (1 to 100).

```python
fps = 30

def frame(t):
    led.fill(hsv(t / 10))   # the whole badge goes once round the colour wheel every 10 seconds
```

Variables that `frame` changes have to be declared `global` in it, as always in Python.

Write your own loop
---
Draw, call `led.show()`, and `sleep()` between frames.

```python
i = 0
while True:
    led.clear()
    led[i] = RED
    led.show()
    i += 1
    sleep(50)
```

A script that ends without defining `frame` leaves its last `led.show()` on the LEDs.

## LEDs

The badge has `led.count` (30) LEDs, numbered **from 0** in the order the data line runs through them. Lua scripts
count from 1. Numbers wrap around, so `-1` is the last LED and `led.count` the first, which makes chases simple.

| | What it does |
| --- | --- |
| `led[i] = color` or `led.set(i, color)` | Sets LED `i`. |
| `led[i]` or `led.get(i)` | The colour of LED `i`, as a number. |
| `led.add(i, color)` | Adds to what LED `i` already has, clipped at full brightness. |
| `led.fill(color)` | Sets every LED. |
| `led.clear()` | Turns every LED off. |
| `led.fade(f)` | Multiplies every LED by `f`: `0.8` each frame leaves a short trail. |
| `led.rotate(n)` | Moves every colour `n` LEDs along the chain (default 1, negative goes back). |
| `led.show()` | Shows what was drawn. Not needed with `frame`. Drawing continues on the same picture. |
| `led.x[i]`, `led.y[i]` | Where LED `i` is, from 0 to 1: `x` from left to right, `y` from top to bottom, as the badge is worn. |

The badge applies brightness and gamma correction, so scripts use the full 0 to 255 range.

## Colours

A colour is a number `0xRRGGBB`, like `0xff8000` for orange, or a tuple `(r, g, b)` with channels from 0 to 255.
`set`, `add` and `fill` also take the three channels as separate arguments. These are predefined: `BLACK`, `WHITE`,
`RED`, `GREEN`, `BLUE`, `YELLOW`, `CYAN`, `MAGENTA`, `ORANGE`, `PURPLE`, `PINK`.

| Function | What it returns |
| --- | --- |
| `rgb(r, g, b)` | A colour from red, green and blue, each 0 to 255. |
| `hsv(h, s, v)` | A colour from hue, saturation and brightness. `h` goes round the colour wheel once from 0 to 1 and wraps around, `s` and `v` are 0 to 1 and default to 1. |
| `mix(a, b, t)` | From colour `a` at `t = 0` to colour `b` at `t = 1`. |
| `dim(color, f)` | The colour with every channel times `f`. |
| `split(color)` | Its red, green and blue, as in `r, g, b = split(led[0])`. |

## Time and shapes

| Function | What it does |
| --- | --- |
| `sleep(ms)` | Waits `ms` **milliseconds**. `time.sleep()` takes seconds, as usual. |
| `now()` | Seconds since the script started. |
| `millis()` | Milliseconds since the script started. |
| `wave(x)` | A smooth wave from 0 up to 1 and back to 0 as `x` goes from 0 to 1, repeating. `wave(t / 4)` breathes every 4 seconds. |
| `tri(x)` | The same in straight lines. |
| `clamp(x, lo, hi)` | `x` limited to `lo`..`hi`, which default to 0 and 1. |
| `lerp(a, b, t)` | From `a` at `t = 0` to `b` at `t = 1`. |

## Buttons

Define `input(button, pressed, seconds)` and the badge calls it each time one of the top two buttons is pressed
(`pressed` is `True`) or let go (`False`). `button` is `'left'` or `'right'`. `seconds` is how long that button was up
before this press, or held down before this release.

```python
speed = 1

def input(button, pressed):
    global speed
    if pressed:
        speed = speed * 2 if button == 'right' else speed / 2

def frame(t, dt):
    ...   # uses speed
```

`input` runs between frames and during `sleep()`, so a script with its own loop has to `sleep()` now and then to get
presses.

## Motion

| Function | What it does |
| --- | --- |
| `accel()` | The acceleration in g along the badge's x, y and z axes, gravity included, as in `x, y, z = accel()`. As the badge is worn, x points right, y up and z out of the front. `None` if it cannot be read. |
| `sound()` | How much the badge shakes above 30 Hz, in mg RMS since the last call. Loud music nearby shows up in it. |

Define `motion(event, detail)` and the badge calls it when it is tapped, turned, shaken or dropped. The events are the
same as [in Lua](LUA.md#motion). `detail` is `None` for those without one.

```python
flash = 0

def motion(event, detail):
    global flash
    if event == 'tap':
        flash = 1

def frame():
    global flash
    led.fill(dim(WHITE, flash))   # every tap flashes the badge white
    flash *= 0.9
```

## I2C

The STEMMA QT connector is on the bus `'i2c21'`. `machine.I2C` is the one from MicroPython's Zephyr port, with all its
[methods](https://docs.micropython.org/en/v1.29.0/library/machine.I2C.html) such as `scan`, `readfrom`, `writeto`,
`readfrom_mem` and `writeto_mem`.

```python
from machine import I2C

i2c = I2C('i2c21')
print([hex(address) for address in i2c.scan()])
print(i2c.readfrom_mem(0x19, 0x0f, 1))   # the accelerometer's ID, b'D'
```

A device that does not answer raises `OSError`. The bus speed and pins are fixed, so the `freq`, `scl` and `sda`
arguments are not available.

Two parts of the badge are on the same bus.

| Address | Part |
| --- | --- |
| `0x19` | Accelerometer. Writing to it can break `accel()` and `motion()` until the badge restarts. |
| `0x6b` | Power management. **Never write to it.** It sets the supply and battery charging voltages, and wrong values can damage the badge or its battery. |

Connected devices must not use these addresses. Drivers for other devices have to be pasted into the script, as it
cannot import other files.

## What is available

The modules `array`, `cmath`, `collections`, `errno`, `gc`, `machine` (I2C only), `math`, `random`, `struct`, `sys` and
`time`. There are no files, so no `open()`, and no `Pin`. Floats are single precision, integers have no size limit.
`print` writes to the badge's console, which the editor shows under "Badge output".

## Limits

- A script gets about 250 KB of memory on rev2 and 38 KB on rev1, which also has to hold the script while it is
  compiled. Scripts of almost nothing but code can run out of it from about 70 KB on rev2 and 12 KB on rev1.
  Comments and tables of colours take little.
- rev1 has no accelerometer and no STEMMA QT connector, so `accel()` and `sound()` return `None` and there is no
  `machine.I2C`.
- Starting anything else on the badge stops the script, also one that loops without a break. Only a single built-in
  call that takes forever, like `sum(range(10**9))`, cannot be stopped. Restart the badge then.
- Bluetooth and USB keep working while a script loops without a break.

## Debugging

Every other LED turns red when a script fails. The editor shows the error, the badge's console the full traceback.
