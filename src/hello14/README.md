# hello14

Can a native app read the **car's own GPS**, so that Android Auto can use it
instead of the phone's? Yes; answered. hello14 is **read only**: it reads ndr's GPS nodes
and writes nothing to any device. Written in C++
([docs/cpp-apps.md](../../docs/cpp-apps.md)).

## Where the GPS is

The chain is in [docs/vehicle-data.md §4.1](../../docs/vehicle-data.md): the
u-blox receiver → `vdev-flexgps` → `/dev/flexgps` → `ndr` → one node per
value under `/dev/ndr/name/sensor/GPS/` (23 nodes, `/etc/hfs.cfg`).
`/dev/flexgps` belongs to ndr, so hello14 never opens it.

Every read is `O_NONBLOCK` from offset 0 (`lseek`, or a fresh `open` if
`lseek` fails). `pread` is refused by ndr, and a blocking read waits for the
next update (§4.1).

## What it does

1. **Inventory** (`hello14.log`): the entries of `/dev/ndr/name/sensor` and
   of the GPS directory, then each node's `stat` and one read of the same
   node in `/dev/ndr/debug/name/…` (hex text?).
2. **Sampling** every 200 ms, until the time is up (default 1200 s, the
   first argument) or the card is pulled. A node's first value is logged in
   full. Every change goes to `var/hello14/gps.txt` (hex + decoded) and
   `var/hello14/gps.bin` (`u32 ms, u16 node, u16 length, bytes`; node = the
   index in `gps.cpp`'s table). Every 10 s the log names the nodes that
   changed and shows Latitude / Longitude.
3. **Live screen**: Latitude, Longitude, Height, Speed, Heading, Fix,
   satellites, HDOP, Time, Date, antenna. Latitude and Longitude are shown
   in every unit that gives a possible angle (1e-7°, 1e-6°, milliarcseconds,
   2^31 = 180°); the unit is 1e-6° (docs/vehicle-data.md §4.1). The screen is hidden
   while the rear camera is up.
4. **Knob click** (either way): `MARK n` in the log with every node's value.
   Use it at moments that you can find on a map later: tunnel in, tunnel out,
   stopped at a known place.
5. At the end: every node's last value and a summary (reads, changes per
   second, empty reads, `EAGAIN`, errors).

A read that waits more than 3 s is logged as `STUCK` (ndr blocked it after
all). The run then ends through quit's watchdog.

## State

Parked and driving [confirmed on the car]: all 23 GPS nodes read without
blocking, `debug/` gives the same bytes as hex text. The record layouts
and units are in [docs/vehicle-data.md §4.1](../../docs/vehicle-data.md):
latitude and longitude in 1e-6°, height in dm, speed in 0.01 km/h, heading
in 0.1°, north/east/vertical speed in cm/s (vertical positive downwards),
UTC time, DOPs in tenths, 10-byte satellite records. Every node is
rewritten once a second (`LowLevel` twice).

Answered: apps read the fix through [common/cargps](../common/cargps/cargps.h)
(`AllGps`), which android_auto and the receiver use for Android Auto's
location. Not planned: what the nodes hold with no reception (a tunnel) and
`LowLevel`; cargps uses a fix only with status 0 and a 2D or 3D fix.
