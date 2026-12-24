# A comet with a fading tail runs along the chain.
# Written as a loop with sleep() instead of frame(), both work.

import random

pos = 0
color = CYAN

while True:
    led.fade(0.75)           # what was drawn before fades into a tail
    led.set(pos, WHITE)      # the head
    led.add(pos - 1, color)  # LED numbers wrap around, -1 is the last LED
    led.show()
    pos += 1
    if pos == led.count:
        pos = 0
        color = hsv(random.random())
    sleep(40)
