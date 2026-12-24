# A pride flag's stripes scroll in a figure 8 around the S.
# Pick the flag below, or 'all' to show each one in turn. Delete some from ORDER
# to only show the others.

import math

flag = 'rainbow'
# rainbow, trans, bi, pan, lesbian, gay, ace, aro, nonbinary, genderfluid,
# genderqueer, agender, intersex, or 'all'

speed = 0.15   # flags per second passing an LED
repeats = 1    # how many times the flag fits around the figure 8
blend = 0.3    # how soft the edge between two stripes is, 0 to 1 of a stripe
cycle = 8      # seconds per flag with 'all'
boost = 0.5    # 0 to 1, deepens pale colours, which LEDs show washed out, but not white and grey

FLAGS = {
    'rainbow':     [0xe40303, 0xff8c00, 0xffed00, 0x008026, 0x004cff, 0x732982],
    'trans':       [0x5bcefa, 0xf5a9b8, 0xffffff, 0xf5a9b8, 0x5bcefa],
    'bi':          [0xd60270, 0xd60270, 0x9b4f96, 0x0038a8, 0x0038a8],
    'pan':         [0xff218c, 0xffd800, 0x21b1ff],
    'lesbian':     [0xd52d00, 0xff9a56, 0xffffff, 0xd362a4, 0xa30262],
    'gay':         [0x078d70, 0x26ceaa, 0x98e8c1, 0xffffff, 0x7bade2, 0x5049cc, 0x3d1a78],
    'ace':         [0x000000, 0xa3a3a3, 0xffffff, 0x800080],
    'aro':         [0x3da542, 0xa7d379, 0xffffff, 0xa9a9a9, 0x000000],
    'nonbinary':   [0xfcf434, 0xffffff, 0x9c59d1, 0x2c2c2c],
    'genderfluid': [0xff76a4, 0xffffff, 0xc011d7, 0x000000, 0x2f3cbe],
    'genderqueer': [0xb57edc, 0xffffff, 0x4a8123],
    'agender':     [0x000000, 0xbcc4c7, 0xffffff, 0xb7f684, 0xffffff, 0xbcc4c7, 0x000000],
    'intersex':    [0xffd800, 0xffd800, 0x7902aa, 0xffd800, 0xffd800],  # a purple ring on yellow
}
ORDER = ['rainbow', 'trans', 'bi', 'pan', 'lesbian', 'gay', 'ace', 'aro',
         'nonbinary', 'genderfluid', 'genderqueer', 'agender', 'intersex']

if flag != 'all' and flag not in FLAGS:
    raise ValueError('unknown flag ' + flag)

# the same colour with its saturation moved towards full by boost
def saturate(c):
    r, g, b = split(c)
    high = max(r, g, b)
    d = high - min(r, g, b)
    if high == 0 or d / high < 0.1:
        return c   # black, white and greys
    if high == r:
        h = (g - b) / d % 6
    elif high == g:
        h = (b - r) / d + 2
    else:
        h = (r - g) / d + 4
    s = 1 - (1 - d / high) * (1 - boost)
    return hsv(h / 6, s, high / 255)

for stripes in FLAGS.values():
    stripes[:] = [saturate(c) for c in stripes]

# led.x and led.y go from 0 to 1 on each axis, the S is this large in mm
W, H = 22.5, 102.1

def gap(a, b):
    dx = (led.x[a] - led.x[b]) * W
    dy = (led.y[a] - led.y[b]) * H
    return math.sqrt(dx * dx + dy * dy)

# where each LED lies along the figure 8, from 0 to 1
place = []
length = 0
for i in range(led.count):
    place.append(length)
    length += gap(i, (i + 1) % led.count)   # the last step closes the 8
place = [p / length for p in place]

# the colour at u along the flag, which repeats every 1
def flag_at(stripes, u):
    n = len(stripes)
    x = u % 1 * n
    k = int(x)
    f = x - k
    c = stripes[k % n]
    if blend > 0 and f > 1 - blend:
        return mix(c, stripes[(k + 1) % n], (f - (1 - blend)) / blend)
    return c

def frame(t):
    name = ORDER[int(t / cycle) % len(ORDER)] if flag == 'all' else flag
    stripes = FLAGS[name]
    for i in range(led.count):
        led[i] = flag_at(stripes, place[i] * repeats - t * speed)
