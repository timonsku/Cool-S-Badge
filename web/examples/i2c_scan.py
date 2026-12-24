# Looks for I2C devices on the STEMMA QT connector once a second. Lights one green
# LED for each and prints their addresses, see "Badge output" below the editor.

from machine import I2C

i2c = I2C('i2c21')
BUILT_IN = {0x19: 'accelerometer', 0x6b: 'power management'}
found = None

while True:
    addresses = i2c.scan()
    if addresses != found:
        found = addresses
        for address in found:
            print(hex(address), BUILT_IN.get(address, 'on the connector'))

    others = [a for a in found if a not in BUILT_IN]
    led.fill(dim(BLUE, 0.1))
    for i in range(len(others)):
        led[i] = GREEN
    led.show()
    sleep(1000)
