# A snake winds along the S and eats the apples in its way, growing with each one.
# The top right button makes it faster, the top left one slower.

import random

speed = 6            # LEDs per second
SLOWEST, FASTEST = 1, 40
START_LENGTH, LONGEST = 3, 20

head = 0             # where the head is along the chain, with a fraction
length = START_LENGTH

# whether LED i is part of the snake
def on_snake(i):
    return any((int(head) - k) % led.count == i for k in range(length))

def new_apple():
    global apple
    apple = random.randrange(led.count)
    while on_snake(apple):
        apple = random.randrange(led.count)

new_apple()

# Called as soon as a top button is pressed or let go, between frames.
def input(button, pressed):
    global speed
    if not pressed:
        return
    if button == 'right':
        speed = min(speed * 1.5, FASTEST)
    else:
        speed = max(speed / 1.5, SLOWEST)

def frame(t, dt):
    global head, length
    before = int(head)
    head += speed * dt
    # every LED the head passed this frame, so a fast snake does not jump over the apple
    for i in range(before + 1, int(head) + 1):
        if i % led.count == apple:
            length += 1
            if length > LONGEST:
                length = START_LENGTH
            new_apple()

    led.clear()
    led[apple] = RED
    for k in range(length):
        # bright at the head, dimmer towards the tail
        led[int(head) - k] = hsv(0.3, 1, 1 - 0.8 * k / length)
