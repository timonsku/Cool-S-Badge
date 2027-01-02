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

## Beats

Rev2 badges feel the beat of music that shakes them a little, like bass from a speaker nearby or music through the
table they lie on. Define `beat(bpm)` and the badge calls it on every beat, and `frame` right after it.

```python
hue = 0

def beat():
    global hue
    hue += 0.1   # another colour on every beat

def frame():
    led.fill(hsv(hue, 1, 1 - beat_phase()))   # bright on the beat, then fading
```

| | What it does |
| --- | --- |
| `beat(bpm)` | Yours to define. `bpm` is the tempo in beats per minute, or `None` while it is not known. |
| `beat_phase()` | How far the music is from one beat to the next, from 0 on the beat to 1. Stays at 1 while there are no beats. |

At first every strong hit counts as a beat, and the LEDs can follow about 15 ms after it. With clear drums the badge
knows the tempo after two to three seconds, with other music it takes longer. From then on it calls `beat` a little
early, so that the LEDs change right on the beat. It keeps going for a few beats when the music pauses.

Tempos from 70 to 200 bpm are found. Slow music may be followed at twice its tempo and fast music at half of it.
Quiet music and music without drums can lead to wrong beats or none.

You can dance with the badge around your neck. It ignores most of the movement, but it needs louder music than when it
lies still, and moving without music still leads to some wrong beats.

The web UI's Settings tab has more to adjust under Advanced, once "Show advanced settings" is on. Changes apply right
away, also while a script runs, and to all scripts on the badge.

| | When to change it |
| --- | --- |
| Slowest and fastest tempo | The badge follows your music at twice or half its tempo. |
| Certainty needed to follow a tempo | Raise it to avoid wrong beats, lower it to find the tempo sooner. |
| Keep going through breaks | The beats should go on while the drums pause. They also go on after the music has ended. |
| Ignore movement | Raise it if dancing causes wrong beats, lower it if the badge misses quiet music while you move. |
| Show beats earlier or later | The LEDs seem to be ahead of the music or behind it. |
| Weakest single hit | Raise it, or turn single hits off, if there are wrong beats before the tempo is known. |

`beat` runs between frames and during `sleep()`, so it comes late while the script is busy with something else.

## Nearby badges

Badges notice each other over Bluetooth and can send each other messages, without pairing. All of them need
firmware newer than v0.14, and "Cool Chaos Communication" turned on in the web UI's Settings tab, which it is by
default.

Define `nearby(count, proximity)` and the badge calls it when the script starts and whenever something changes. `count`
is the number of badges in range. `proximity` is how close the closest one is, from 0 (barely in range) to 1 (side by
side), and 0 if there is none.

```python
badges = 0

def nearby(count, proximity):
    global badges
    badges = count

def frame():
    led.clear()
    for i in range(min(badges, led.count)):
        led[i] = GREEN   # one LED for each badge in range
```

The proximity comes from the signal strength, averaged over about 2 seconds, so treat it as a rough value. It also
depends on how the badges are turned and on who stands in between. The weaker antenna of rev1 is made up for. Leave out
`proximity` to be called only when the number changes. A badge that leaves still counts for about 15 seconds. At most
128 are counted.

`badges()` returns a list of the badges in range, the closest first. Send a message to any of them with `send`, and
define `receive` to get theirs.

| | What it does |
| --- | --- |
| `badges()` | List of the badges in range. The first call starts looking for them unless the script has `nearby` or `receive`, so it returns an empty list. |
| `badge.send(data)` | Sends text or bytes, at most 200 bytes, to this badge only. `False` if it is not in range any more, too many messages are waiting or the service is turned off. |
| `badge.proximity` | How close the badge is right now, from 0 to 1. 0 if it is gone. |
| `badge.address` | Its address, 6 bytes of which the last four are in its default name |
| `receive(data, sender)` | The badge calls it once for each message. `data` is always `bytes`, `data.decode()` makes text of it. `sender` is the badge that sent it, so `sender.send(...)` answers. |

```python
flash = 0

def input(button, pressed):
    if pressed:
        for badge in badges():
            badge.send('hello')

def receive(data, sender):
    global flash
    flash = 1
    if data == b'hello':
        sender.send('hi')   # only to the badge that said hello

def frame():
    global flash
    led.fill(dim(PINK, flash))
    flash *= 0.9
```

The same badge is always equal, so `sender in badges()` works, and so does a dictionary with badges as keys, for example
to count points for each.

- `send` returns at once and the badge connects in the background. The first message to a badge takes about half a second,
  further ones about a tenth. The connection stays open for 3 seconds after the last one.
- Messages to one badge arrive in order. One that cannot be delivered within 30 seconds is lost, and so is one that no
  running script receives.
- The badge connects to one other badge at a time, so a message to many of them takes a while to reach all.
- Anyone in range can send messages, so check what you receive.
- The badge does not listen for others while files are copied to it.

### Passing on a script

`share()` sends a copy of the running script to every badge in range at that moment, and they run it right away,
whatever they were showing. It returns `True` when sending has started, and `False` while a script is still being sent
or if the service is turned off.

```python
def input(button, pressed):
    if pressed:
        share()   # a top button passes this script on
```

- The badge looks for others for 20 seconds and passes the script on to one after the other. A script larger than 16 KB
  raises `ValueError`.
- The script keeps running meanwhile, but the badge does not take scripts from others.
- Badges that already run or have saved exactly the same script ignore it.
- `share()` sends the script as it was started. If its file has changed since, it raises `RuntimeError`.
- Only the script itself is sent, without the values of its variables.
- A badge keeps a received script in memory only. Its owner can reject or save it, see
  [Nearby badges](../README.md#nearby-badges) in the README.

`proximity.py` and `boop.py` are short scripts to start with, one lights an LED for each badge in range and the other
sends them a message. `color_throw.py` sends colours and `pass_it_on.py` itself. New badges start with `cool_chaos.py`,
which shows the badges in range. All are in [web/examples](../web/examples).
[CHAOS.md](CHAOS.md) describes what is sent, for devices other than badges.

## I2C

The STEMMA QT connector is on the bus `'i2c21'`. `machine.I2C` is the one from MicroPython's Zephyr port, with all its
[methods](https://docs.micropython.org/en/v1.29.0/library/machine.I2C.html) such as `scan`, `readfrom`, `writeto`,
`readfrom_mem` and `writeto_mem`.

```python
from machine import I2C

i2c = I2C('i2c21')
print([hex(address) for address in i2c.scan()])
print(i2c.readfrom_mem(0x44, 0x00, 2))   # two bytes from register 0 of the device at 0x44
```

A device that does not answer raises `OSError`. The bus speed and pins are fixed, so the `freq`, `scl` and `sda`
arguments are not available.

The badge's own accelerometer (`0x19`) and power management (`0x6b`) are on the same bus. Scripts can neither read nor
write them. `scan` leaves them out and everything else raises `OSError`. Use `accel()`, `sound()` and `motion` for the
accelerometer.

Connected devices must not use these two addresses. Drivers for other devices have to be pasted into the script, as it
cannot import other files.

## What is available

The modules `array`, `cmath`, `collections`, `errno`, `gc`, `machine` (I2C only), `math`, `random`, `struct`, `sys` and
`time`. There are no files, so no `open()`, and no `Pin`. Floats are single precision, integers have no size limit.
`print` writes to the badge's console, which the editor shows under "Badge output".

## Limits

- A script gets about 250 KB of memory on rev2 and 38 KB on rev1, which also has to hold the script while it is
  compiled. Scripts of almost nothing but code can run out of it from about 70 KB on rev2 and 12 KB on rev1.
  Comments and tables of colours take little.
- rev1 has no accelerometer and no STEMMA QT connector, so `accel()` and `sound()` return `None`, `beat` is never
  called and there is no `machine.I2C`.
- Starting anything else on the badge stops the script, also one that loops without a break. Only a single built-in
  call that takes forever, like `sum(range(10**9))`, cannot be stopped. Restart the badge then.
- Bluetooth and USB keep working while a script loops without a break.

## Debugging

Every other LED turns red when a script fails. The editor shows the error, the badge's console the full traceback.

The [simulator](SIMULATOR.md) runs scripts on your computer, also on several simulated badges that talk to each other.
