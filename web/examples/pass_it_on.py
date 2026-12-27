# A slow comet in a colour of your choice, made to be passed on. Press a top button to send
# this script to every badge in range. Each of them can send it on, or reject it by pressing
# both top buttons together.

import random

COLOR = None     # your colour, like PINK or 0xff8000. With None each badge picks a random one.
LAP = 5          # seconds from one end of the chain to the other
TAIL = 15        # length of the tail in LEDs

color = COLOR or hsv(random.random())

def input(button, pressed):
    if pressed:
        share()

def frame(t):
    head = t / LAP * led.count
    for i in range(led.count):
        behind = (head - i) % led.count
        light = max(1 - behind / TAIL, behind - led.count + 1, 0)   # the tail, or the next LED fading in
        led[i] = dim(color, light)
