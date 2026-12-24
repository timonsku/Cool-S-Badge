# Rainbow stripes at 45 degrees that roll downhill. Tilt the badge and the
# colours scroll along x and y with the acceleration.

stripes = 1.5   # how many rainbows fit across the badge
speed = 0.5     # how far the colours scroll per second at 1 g

# how far the rainbow has scrolled along led.x and led.y
ox = oy = 0

def frame(t, dt):
    global ox, oy
    x, y, z = accel()

    # accel() points away from the ground, so downhill is the other way.
    # Its y points up and led.y down, so y keeps its sign.
    ox -= x * speed * dt
    oy += y * speed * dt

    for i in range(led.count):
        # x + y is the same along each 45 degree stripe
        led[i] = hsv((led.x[i] - ox + led.y[i] - oy) * stripes / 2)
