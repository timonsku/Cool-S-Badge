# Random twinkles on a dim blue background.

import random

def frame():
    led.fade(0.9)
    for i in range(led.count):
        # the background is the floor the twinkles fade down to
        r, g, b = split(led[i])
        led[i] = r, g, max(b, 24)
    if random.random() < 0.3:
        led[random.randrange(led.count)] = mix(WHITE, YELLOW, random.random())
