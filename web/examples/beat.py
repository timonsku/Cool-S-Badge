# Pulses to the beat of music that is loud enough to shake the badge a little, like
# bass from a speaker on the same table or at a concert. While there is no beat, a faint glow spreads
# slowly from the middle over the whole S. Needs the accelerometer of a rev2 badge and firmware 0.16+

GLOW = dim(BLUE, 0.5)

# how far each LED is from the middle, up to 1 at the top and bottom
away = [abs(y - 0.5) * 2 for y in led.y]

hue = 0
last_beat = 0   # in seconds, like t

def beat():
    global hue, last_beat
    hue += 0.13   # another colour on every beat
    last_beat = now()

def frame(t):
    phase = beat_phase()   # 0 on the beat, 1 right before the next one or without a beat
    for i in range(led.count):
        if phase < 1:
            ring = 1 - abs(away[i] - phase) * 4
            flash = 1 - phase * 3
            led[i] = hsv(hue + away[i] * 0.1, 1, clamp(max(ring * (1 - phase), flash)))
        else:
            # a wave every 3 seconds, which reaches the top and bottom 2 seconds after the middle
            calm = max(t - last_beat - away[i] * 2, 0)
            led[i] = dim(GLOW, wave(calm / 3))
