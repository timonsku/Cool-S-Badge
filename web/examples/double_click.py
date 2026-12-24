# Double-click the top right button for the next colour, the top left one for the previous.
# A single press does nothing.

DOUBLE_CLICK = 0.3   # the most seconds between two presses of a double click
hue = 0              # the colour, from 0 to 1 round the colour wheel

def input(button, pressed, seconds):
    global hue
    # on a press, seconds is how long the button was up since it was let go
    if pressed and seconds < DOUBLE_CLICK:
        if button == 'right':
            hue += 0.1
        else:
            hue -= 0.1

def frame():
    led.fill(hsv(hue, 1, 0.5))
