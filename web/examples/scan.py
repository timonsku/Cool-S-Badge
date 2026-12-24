# A bar of light sweeps from the top of the S to the bottom and back,
# using each LED's position (led.y) instead of its place in the chain.

width = 0.15

def frame(t):
    y = tri(t / 3)   # 0 at the top, 1 at the bottom, 3 seconds per sweep
    for i in range(led.count):
        level = clamp(1 - abs(led.y[i] - y) / width)
        led[i] = dim(ORANGE, level)
