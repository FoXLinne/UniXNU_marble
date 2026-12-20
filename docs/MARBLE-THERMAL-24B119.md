# Thermal sampling and CPU limits on marble

The SM7475 board has two TSENS v2 controllers. The sensor numbers come
from the complete marble DTS. They differ from the three-controller layout
of [Sheng](https://github.com/UniXNU/UniXNU-sheng/blob/358df514adf25918951b6391954964776d215315/package/ThermalProbe.cpp).

| Group | Controller | Channels |
| --- | ---: | --- |
| Efficiency | 1 | 1–4 |
| Performance | 0 | 5–10 |
| Prime | 0 | 11–13 |
| GPU | 0 | 14–15 |
| CPUSS | 0 | 1–4 |
| DDR | 1 | 9 |
| Camera | 1 | 14–15 |

The default is off. `marble-thermal=1` enables read-only temperature
sampling. Mode 2 also applies software ceilings to subsequent CPU votes
and records the ceiling, requested LUT frequency and EPSS domain-state
readback. The sampler does not change calibration or hardware trip points.
It skips suspended intervals, samples every 500 ms while lit and every
second with the display off. Stale thermal votes expire after three periods.
Only enabled channels carrying a valid conversion enter the group maximum.
The hardware DVFS and LMh mechanisms remain in control. The current GPU
temperature is observed only.

The host observer reads snapshots less frequently than the sampler.
The ranges below are observed values during boot and lock-screen activity,
not sustained workload limits. Simultaneous requested and reported clocks
can differ. A successful write readback does not guarantee residency.

| Run | E / P / prime observed peaks (°C) | GPU peak (°C) | Battery (°C) |
| --- | --- | ---: | --- |
| system40 | 74.2 / 80.9 / 82.1 | 58.0 | 28.5–31.1 |
| system41 | 76.1 / 79.7 / 78.5 | 58.4 | 29.7–32.5 |
| system42 | 73.4 / 78.5 / 82.8 | 59.6 | 30.8–33.0 |

All three CPU domains reached the highest selected normal operating
points (1804.8, 2496 and 2918.4 MHz). system41 registered no performance
vote write/read mismatches. Its observed prime request went down to
787.2 MHz, while the lowest sampled domain-state reading was 1536 MHz.
A residency trace under controlled background work is needed to explain
that difference. Neither run establishes a cooling benefit from software
limits. A valid comparison requires equal initial temperature, charge
state, screen brightness, cooling and workload.
