# A rainbow scrolls down the badge, from the top of the S to the bottom.
# Colour follows each LED's height (led.y), not its place in the chain.

speed = 0.3     # rainbows per second passing an LED
stripes = 1.5   # how many rainbows fit from top to bottom

def frame(t):
    for i in range(led.count):
        led[i] = hsv(led.y[i] * stripes - t * speed)
