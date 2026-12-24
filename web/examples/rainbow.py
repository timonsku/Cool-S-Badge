# A rainbow that flows along the LED chain.

fps = 50

def frame(t):
    for i in range(led.count):
        led[i] = hsv(i / led.count - t * 0.2)
