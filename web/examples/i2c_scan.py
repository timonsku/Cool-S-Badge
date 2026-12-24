# Looks for I2C devices on the STEMMA QT connector once a second. Lights one green
# LED for each and prints their addresses, see "Badge output" below the editor.

from machine import I2C

i2c = I2C('i2c21')
found = None

while True:
    addresses = i2c.scan()
    if addresses != found:
        found = addresses
        for address in found:
            print('found a device at', hex(address))

    led.fill(dim(BLUE, 0.1))
    for i in range(len(found)):
        led[i] = GREEN
    led.show()
    sleep(1000)
