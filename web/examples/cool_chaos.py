# Cool Chaos Communication proximity sample script. Pulses run from the middle of the S to both ends, white while
# no badge is in range. The first badge turns them pink and each further one extends the
# spectrum, until four make a rainbow that flows without a gap. The closer the closest
# one is, the faster it goes. New badges start with this script.

FULL = 4         # badges for the whole rainbow
PULSE = 0.2      # length of a pulse, 1 is from the middle of the S to its ends
BAND = 0.4       # length each badge after the first adds
TAIL = 0.3       # length over which a pulse fades out
PINK_HUE = 0.9
ENDLESS = 99

badges = 0       # in range
interval = 3     # seconds from one pulse, or one rainbow, to the next
shown = 0        # badges the current pulse shows
head = 9         # how far its front is from the middle
length = 0       # of the pulse with its tail
travel = 1       # how far it moves in one interval

# how far each LED is from the middle of the S, which lies between two LEDs
away = [abs(i - 15.5) / (15.5 if i < 15.5 else 13.5) for i in range(led.count)]

# Called when the script starts and whenever badges come, leave or move.
# proximity is how close the closest one is, from 0 (barely in range) to 1 (side by side).
def nearby(count, proximity):
    global badges, interval
    badges = count
    interval = 3 - 2 * proximity

def frame(t, dt):
    global shown, head, length, travel
    rainbow = FULL * BAND
    head += travel * dt / interval

    if length == ENDLESS:
        if badges < FULL:
            length = head + TAIL    # let the rainbow run out
        elif head > rainbow + 1.1:
            head -= rainbow
    elif head > length + 1:         # the tail has left the S
        shown = min(badges, FULL)
        head = -0.1
        length = PULSE + max(shown - 1, 0) * BAND + TAIL
        travel = length + 1.1
        if shown == FULL:
            length = ENDLESS
            travel = rainbow

    for i in range(led.count):
        behind = head - away[i]
        light = clamp(min(1 + behind * 10, (length - behind) / TAIL))    # a soft front and the tail
        if shown == 0:
            led[i] = dim(WHITE, light)
        else:
            along = behind - PULSE / 2
            if shown < FULL:
                along = clamp(along, 0, (shown - 1) * BAND)
            led[i] = hsv(PINK_HUE + along / rainbow, 1, light)
