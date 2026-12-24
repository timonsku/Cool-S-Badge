# A sound meter that listens through the accelerometer. It adjusts to the quietest
# and loudest levels of the last while. Needs the accelerometer of a rev2 badge.

floor = None     # the level with nothing playing, in mg
peak = 0         # the loudest lately above the floor, fades slowly
shown = 0        # the meter, rises at once and falls slowly
loudest = 0      # since the last print
next_print = 1

def frame(t, dt):
    global floor, peak, shown, loudest, next_print
    mg = sound()
    if mg is None:
        led.fill(dim(RED, wave(t) * 0.3))   # no accelerometer, as on rev1
        return
    if t < 0.5:
        return   # the first samples settle

    # the floor drops at once and creeps up over half a minute
    if floor is None or mg < floor:
        floor = mg
    else:
        floor += (mg - floor) * dt / 30

    signal = max(0, mg - floor * 1.3)
    peak = max(signal, peak * (1 - dt / 4), 0.5)
    shown = max(signal / peak, shown - dt * 2)
    loudest = max(loudest, mg)

    for i in range(led.count):
        height = 1 - led.y[i]   # 0 at the bottom, 1 at the top
        if height < shown:
            led[i] = hsv(0.33 - height * 0.33)
        else:
            led[i] = dim(BLUE, 0.05)

    if t >= next_print:
        print(f'sound: quiet {floor:.2f} mg, loudest {loudest:.2f} mg')
        loudest = 0
        next_print += 1
