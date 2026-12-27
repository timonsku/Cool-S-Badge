# Press a top button to throw a random colour at every badge in range that runs this script too.

import random

color = WHITE
level = 0        # how bright it still is

def show(new):
    global color, level
    color = new
    level = 1

def input(button, pressed):
    if pressed:
        show(hsv(random.random()))
        for badge in badges():   # the closest one first
            badge.send(bytes(split(color)))   # red, green and blue

# Called for each message another badge sent.
def receive(data, sender):
    if len(data) == 3:
        show(rgb(*data))

def frame(t, dt):
    global level
    level = max(level - dt, 0)   # fades out within a second
    led.fill(dim(color, level))
