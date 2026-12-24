# Every event of the accelerometer. The colour shows which side faces up,
# a tap flashes white, a double tap sends a rainbow down the S, jolts
# sparkle, the badge dims when it lies still and glows red while falling.
# Needs the accelerometer of a rev2 badge.

import random

colors = {
    'top': BLUE, 'bottom': RED, 'left': GREEN, 'right': YELLOW, 'front': PURPLE, 'back': CYAN,
}
base = BLUE      # from the side facing up
level = 1        # dimmed while still
target = 1
flash = 0        # from a tap
rainbow = -1     # how far the double tap rainbow got, -1 when there is none
falling = 0      # red after a fall

def motion(event, detail):
    global base, target, flash, rainbow, falling
    if event == 'orientation':
        base = colors[detail]
    elif event == 'tap':
        flash = 1
    elif event == 'double_tap':
        rainbow = 0
    elif event == 'jolt':
        led[random.randrange(led.count)] = WHITE
    elif event == 'still':
        target = 0.15
    elif event == 'moving':
        target = 1
    elif event == 'freefall':
        falling = 1

def frame(t, dt):
    global level, flash, rainbow, falling
    if accel() is None:
        led.fill(dim(RED, wave(t) * 0.3))   # no accelerometer, as on rev1
        return

    level += (target - level) * clamp(dt * 2)
    led.fade(0.85)   # what was drawn before fades, so sparkles leave a trail
    for i in range(led.count):
        color = dim(base, level * 0.5)
        if rainbow >= 0:
            # a band of colour moving down the S in a second
            d = abs(led.y[i] - rainbow)
            color = mix(color, hsv(led.y[i]), clamp(1 - d * 4))
        color = mix(color, WHITE, flash)
        color = mix(color, RED, falling)
        # keep the brighter of the faded picture and the new colour
        r1, g1, b1 = split(led[i])
        r2, g2, b2 = split(color)
        led[i] = max(r1, r2), max(g1, g2), max(b1, b2)

    flash *= 0.8
    falling = max(falling - dt, 0)
    if rainbow >= 0:
        rainbow += dt * 1.3
        if rainbow > 1.3:
            rainbow = -1
