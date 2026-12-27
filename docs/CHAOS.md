# Cool Chaos Communication

How badges notice each other, send each other messages and pass on scripts, for anything else that wants to join in.
Scripts on the badge use the functions in [PYTHON.md](PYTHON.md#nearby-badges) instead.

It is part of the rev2 firmware and the large rev1 firmware, from firmware newer than v0.14. Badges notice each other
through Bluetooth LE advertisements. Messages and scripts are never part of an advertisement, a badge connects to each
badge it sends one to. There is no pairing, and nothing is encrypted or signed, so anyone in range can send messages and
scripts.

| | UUID |
| --- | --- |
| Service | `c001c4a0-5a3a-4a2a-9e0a-9faa62ad81df` |
| Message characteristic | `c001c4a1-5a3a-4a2a-9e0a-9faa62ad81df` |
| Script characteristic | `c001c4a2-5a3a-4a2a-9e0a-9faa62ad81df` |

## Advertisement

The advertisement only says that a badge is here and is always the same. It is an extended advertisement on LE Coded PHY,
which reaches the farthest. A badge sends it every 500 ms. While its script has `receive()` it is every 200 ms, because
others have to hear it before they can connect. Finding badges needs Bluetooth 5 with LE Coded, which many phones and
computers do not support.

It is separate from the one apps connect to and has a random static address of its own, the badge's with the lowest bit
of its first byte flipped. A badge with the address `C2:11:22:33:44:55` advertises the service as `C3:11:22:33:44:55`.

It holds neither a name nor flags, only a "Service Data - 128-bit UUID" field (type `0x21`). The service UUID in it is
followed by

| Bytes | |
| --- | --- |
| 1 | Version of this format, `1` |
| 1 | Correction, signed. The dB to add to the signal strength to make up for the sender's antenna, `0` for rev2 and `8` for rev1. |

An advertisement with the service UUID always counts as a badge, also with another version or nothing after the UUID. A
badge is gone when it has not been heard for 15 seconds. Time in which the badge itself cannot listen does not count.

Others can connect while the badge has room for another badge and takes scripts or messages.

### Proximity

The badge adds the sender's correction and its own to the strength of the received signal and averages the result, with
each new advertisement making up a quarter. -90 dBm and less is proximity 0, -50 dBm and more is 1, and linear in
between.

## Connections

A badge that has a message or a script for another one connects to it. The connection starts on LE Coded and stays there
for messages. It stays open until nothing was sent for 3 seconds, so that an answer does not have to connect again. If
something is waiting for another badge, it closes right away. Either side can send while it is open.

A badge has room for one connection to another badge, one from another badge and one from an app. If several want to
reach the same badge, they take turns.

Badges connect from their normal address, not the one they advertise the service with. A badge takes whoever connects to
the address of this advertisement for a badge and flips that bit to get the address to answer to.

Both characteristics answer a write with one of these errors if they do not take it.

| Error | |
| --- | --- |
| `0x80` | Not wanted. Do not try again. |
| `0x81` | Busy, try again later |
| `0x82` | The script or its offer is damaged |

## Messages

A message goes to one badge only. The sender connects to it and writes up to 200 bytes to its message characteristic,
each write is one message. The badge answers with `0x80` if no running script has `receive()` or the service is turned
off, and with `0x81` if too many messages are waiting for the script.

The sending badge tries for 30 seconds, then the message is lost. If the connection breaks just after a message arrived,
it can arrive twice.

Apps can send messages as well, over the same connection they use for everything else. The script can answer them like a
badge. The answer comes as a notification, or waits up to 30 seconds to be read from the characteristic if the app has
not subscribed to them.

## Scripts

Python scripts of up to 16 KB go to the script characteristic. The first write is the offer.

| Bytes | |
| --- | --- |
| 32 | SHA-256 of the script |
| 2 | Size of the script, little endian |
| 2 | Size it is sent in, little endian. The script is compressed if this is smaller. |
| 1 to 54 | File name, in the characters a file on the badge can have |

The writes after it are the script in order, each as long as fits into one write, at most 512 bytes. The script starts
after the last one if its SHA-256 is right.

The hash and the size are those of the script itself, not compressed. The compression is raw deflate. The badge unpacks in place in a buffer of 16400 bytes, with the compressed
data at its end, so a script of nearly 16 KB that hardly gets smaller has to be sent as is.

The badge does not want a script that is running, saved in the `py` folder, on the list of blocked scripts or did not
start before, or any if "Receive scripts" is turned off. It is busy while another script is being sent or received.

The sending badge looks for others for 20 seconds and goes through all it finds one by one, the closest first. It
switches the connection to LE 2M, which is much faster but does not reach as far. If that fails, it tries up to six more
times and stays on LE Coded.
