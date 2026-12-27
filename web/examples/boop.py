# A rainbow flows along the LED chain. Press a top button to boop all badges nearby that run
# this script too. Their rainbow then rushes from the middle to both ends for 2 seconds.

MIDDLE = 15.5       # the middle of the S lies between two LEDs

fast_until = 0      # the time in seconds at which the rainbow calms down again

# The badge calls this when a top button is pressed or let go.
def input(button, pressed):
    if pressed:
        for badge in badges():
            badge.send('boop')

# The badge calls this for every message that arrives.
def receive(data, sender):
    global fast_until
    if data == b'boop':             # messages arrive as bytes, so the text needs a b in front
        fast_until = now() + 2

def frame(t):
    for i in range(led.count):
        if t < fast_until:
            led[i] = hsv(abs(i - MIDDLE) / 15 - t * 1.5)
        else:
            led[i] = hsv(i / led.count - t * 0.2)
