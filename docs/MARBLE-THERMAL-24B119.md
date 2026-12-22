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
| system43 | 75.7 / 81.3 / 79.7 | 59.6 | 30.3–32.7 |

All three CPU domains reached the highest selected normal operating
points (1804.8, 2496 and 2918.4 MHz). system41 registered no performance
vote write/read mismatches. Its observed prime request went down to
787.2 MHz, while the lowest sampled domain-state reading was 1536 MHz.
A residency trace under controlled background work is needed to explain
that difference. Neither run establishes a cooling benefit from software
limits. A valid comparison requires equal initial temperature, charge
state, screen brightness, cooling and workload.

## Paired EPSS samples

system43 reads PERF_STATE before and after DOMAIN_STATE in the existing
thermal worker. Both PERF_STATE reads must match the cached row. Missing
or zero frequencies are discarded. The counters separate panel-on and
panel-off samples. They measure sampling frequency, not residency time.
Changes between reads can still be missed.

| Domain | Screen | Valid | Below / equal / above request | Floor requests | Above floor during floor request | Lowest floor readback |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Prime | On | 107 | 1 / 30 / 76 | 52 | 52 | 2592 MHz |
| Prime | Off | 52 | 0 / 14 / 38 | 25 | 11 | 787.2 MHz |
| Performance | Off | 52 | 0 / 52 / 0 | 14 | 0 | 633.6 MHz |
| Efficiency | Off | 52 | 9 / 43 / 0 | 6 | 0 | 288 MHz |

The prime domain did reach its requested minimum after the display went
off. The higher samples may include background work or a separate vote.
This measurement cannot distinguish those causes. The efficiency-domain
300 MHz source-zero LUT entry also has a different representation from
the 19.2 MHz domain-state units. Do not classify 288 MHz as proof of a
thermal limit. The initial 27 invalid performance-domain samples during
boot were excluded.

## PDMEM and per-core votes on system46

The [Sheng EPSS implementation](https://github.com/UniXNU/UniXNU-sheng/blob/358df514adf25918951b6391954964776d215315/package/CpuFreqProbe.cpp#L183-L196)
checks DCVS_CTRL bit 0 for per-core performance rows. On Marble the
observer read 0xb10 on all three domains. The bit was clear and no
additional rows were accessed. PDMEM and PERF_STATE agreed in all
20 valid host observations per domain. This makes a persistent mismatch
between those two request registers unlikely in this run.

All 55 accepted screen-off prime samples in the thermal worker exceeded
the requested frequency. For the 20 floor requests the lowest observed
state was 1536 MHz. The earlier 787.2 MHz observation on system43 rules
out a permanent 1536 MHz minimum across runs. Check independent votes,
residency and whether an idle-domain state represents the last active
clock before changing the governor. In this run the battery observations
ranged from 29.9 to 32.0°C and the highest sampled die value was 85.6°C.

```sh
python3 scripts/tests/check_marble_epss_observer.py
python3 scripts/marble_epss_observer.py "$RUN"
```

## CPU7 residency on system47

The existing thermal worker attempts one nonblocking read of CPU7 idle
accounting after a stable EPSS sample. Idle and minimum-request ticks
include intervals still in progress. The decoder skips repeated rows,
torn reads, backwards counters and intervals with different panel states
at their endpoints. An unobserved display transition can still occur
between reads. The numbers measure time outside the idle hook and time
at the requested minimum. They do not measure energy or executed cycles.

Across 13 screen-off intervals CPU7 was active 34.055% of the time and
requested the minimum 55.706% of the time. The first 16.02 seconds were
97.92% active. Over a later 35.03 seconds the active fraction fell to
11.59% and minimum requests covered 74.67% of the interval. The thermal
worker observed 787.2 MHz again. Of 66 valid screen-off clock samples,
46 exceeded the request. Battery readings were 30.0–32.5°C and the
highest observed die temperature was 83.2°C.

During a separate 12.03-second screen-on interval the idle counters did
not advance, CPU7 was marked active and the minimum-request counter
advanced by the full duration. This calls for measuring the age of
the last DVFS decision. Marble currently samples on idle transitions.
[Sheng's governor](https://github.com/UniXNU/UniXNU-sheng/blob/358df514adf25918951b6391954964776d215315/package/CpuFreqProbe.cpp#L1019-L1069)
also wakes on an interval. A stale decision and an independent hardware
vote would require different changes.

```sh
python3 scripts/tests/check_marble_prime_activity.py
python3 scripts/marble_prime_activity.py "$RUN"
```

## Decision age on system48

CPU7 remained active from observation 9 to 10. Its write count and
redundant request count both stayed unchanged. The last DVFS sample
aged from 136.79 to 700.51 nominal 16 ms periods, about 11.21 seconds
at the second observation. The requested row represented 1036.8 MHz
while DOMAIN_STATE reported 2707.2 MHz. The two numbers are different
measurements. They establish a long interval without a fresh governor
decision and do not establish what determined the hardware clock.

A display transition invalidates the timestamp. The host ignores the
UINT64_MAX sentinel and does not use it to compute the maximum age.

## Thermal worker and DVFS on system49

Mode 2 uses the existing TSENS worker to check for stale decisions
after publishing the three thermal ceilings. It attempts the vote
lock once and skips suspend and mismatched panel states. Four missed
nominal periods trigger a fresh utilization calculation. This leaves
the normal idle path and thermal thresholds in place. The sampled
decision age is measured before the worker can refresh that decision.

During the screen-on interval from observations 9 to 12, CPU7 remained
busy. Three consecutive intervals recorded 7, 8 and 7 identical
requests. The request stayed at 2918.4 MHz and the decision age was
between 31 and 33 nominal periods. The worker can therefore service
a busy interval even when the frequency does not need to change.

The worker obtained the lock 157 times with zero misses. It refreshed
40 screen-on and 15 screen-off decisions and changed the prime request
twice. Maximum age at refresh was 62.567 periods (1.001 seconds).
The host sampled 53 screen-off prime states above the request,
including 21 minimum requests with the state at or above 1536 MHz.
CPU7 was active 46.336% of the measured screen-off interval.
The battery ranged from 30.1 to 32.6 °C and the highest host TSENS
sample was 87.6 °C. This boot sample cannot establish a change in
steady-state temperature, energy or sustained performance.

## Gold and Prime observations

The full Marble DTS groups CPU4–6 and CPU7 under the voltage cooling
device `thermal-cluster-1-2`. [Sheng's Gold policy](https://github.com/UniXNU/UniXNU-sheng/blob/358df514adf25918951b6391954964776d215315/package/ThermalPolicy.h#L459-L480)
accounts for both clusters on VDD_APC1. Its limits are specific to SM8550.

`python3 scripts/marble_epss_pairs.py "$RUN"` requires both panel
indicators to be off, matching publication counters, unchanged request
rows, matching PDMEM mirrors and consistent frequency samples. The
registers are read in sequence. These are filtered host observations,
not atomic snapshots or an exhaustive history.

| Gold request and state (MHz) | Prime request (MHz) | Prime state (MHz) | system47 | system48 | system49 |
| --- | --- | --- | ---: | ---: | ---: |
| 633.6 | 787.2 | 787.2 | 2 | 0 | 0 |
| 1209.6 | 787.2 | 1536 | 0 | 4 | 5 |
| 1209.6 | 1171.2 | 1536 | 5 | 7 | 6 |

The two lowest Gold samples came from a single boot. A shared limit
is plausible, but workload, firmware and sample timing could also
account for this association. No voltage change follows from it.

In system50 the worker completed 252 checks and skipped three busy
locks. It refreshed 53 decisions with a maximum prior age of 1.001 s.
All 151 accepted screen-off Prime measurements exceeded the request.
CPU7 was active for 28.456% of the measured 150.15 seconds. The stricter
joint filter retained ten host samples with Gold at 1209.6 MHz and
Prime at 1536 MHz. Three requested 787.2 MHz and seven requested
1171.2 MHz on Prime. The filter discards later samples once a missed
publication causes the sequence counters to differ. This reduces
coverage and cannot establish a workload-independent frequency floor.
