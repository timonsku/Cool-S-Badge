# A dot runs along the LEDs. The top right button makes it faster, the top left one slower.

speed = 10        # LEDs per second
position = 0      # where the dot is

# the badge calls this when a top button is pressed or let go
def input(button, pressed):
    global speed
    if pressed and button == 'right':
        speed = speed + 5
    if pressed and button == 'left':
        speed = max(speed - 5, 5)

# the badge calls this 50 times a second
def frame(t, dt):
    global position
    position = position + speed * dt
    led.clear()
    led[position] = WHITE
