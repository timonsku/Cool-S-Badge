# Flickering flames, hottest at the bottom of the badge.

import random

fps = 30
heat = [0] * led.count

def frame():
    for i in range(led.count):
        # the lower the LED (y towards 1), the more heat it gets
        target = led.y[i] ** 2 * (0.6 + 0.4 * random.random())
        h = heat[i] = lerp(heat[i], target, 0.3)
        # black, red, orange, yellow
        led[i] = clamp(h * 3) * 255, clamp(h * 3 - 1) * 200, clamp(h * 3 - 2) * 80
