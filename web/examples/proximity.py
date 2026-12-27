# One LED lights up for each badge nearby. It is green for a badge that is very close,
# and gets whiter the further away the badge is.

found = []       # the badges nearby

# The badge calls this whenever another badge comes or goes.
def nearby(count):
    global found
    found = badges()[:led.count]     # the closest ones first, at most one for each LED
    print(count, 'badges nearby')    # shows up under "Badge output" in the editor

def frame():
    led.clear()
    for i in range(len(found)):
        badge = found[i]
        # proximity goes from 0 (far away) to 1 (very close), here it is how strong the colour is
        led[i] = hsv(1 / 3, badge.proximity)    # 1 / 3 is green on the colour wheel
