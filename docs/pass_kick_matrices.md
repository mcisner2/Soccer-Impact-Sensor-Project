# Pass / kick matrices, 11/22 runs (112 logged events)

Rows = what the touch really was. Columns = what the detector said. "Merged" = the event was folded into a taller neighbour (no event of its own).
Truth = the run's intended class, flipped where the `wrong` column was 1. 47 true kicks, 65 true passes.

## Old code, as it ran in the field
| | KICK | PASS | merged | |
|---|---|---|---|---|
| **Run 1** true KICK | 3 | 5 | 0 | 8 |
| **Run 1** true PASS | 21 | 13 | 0 | 34 |
| **Run 2** true KICK | 27 | 12 | 0 | 39 |
| **Run 2** true PASS | 7 | 24 | 0 | 31 |
| **Both** true KICK | 30 | 17 | 0 | 47 |
| **Both** true PASS | 28 | 37 | 0 | 65 |

Correct: Run 1 16/42 (38%), Run 2 51/70 (73%), both 67/112 (60%).

## New code, refractory 700 ms (the proposed setting)
| | KICK | PASS | merged | |
|---|---|---|---|---|
| **Run 1** true KICK | 4 | 3 | 1 | 8 |
| **Run 1** true PASS | 6 | 25 | 3 | 34 |
| **Run 2** true KICK | 35 | 4 | 0 | 39 |
| **Run 2** true PASS | 6 | 25 | 0 | 31 |
| **Both** true KICK | 39 | 7 | 1 | 47 |
| **Both** true PASS | 12 | 50 | 3 | 65 |

Correct among surviving events: Run 1 29/38 (76%), Run 2 60/70 (86%), both 89/108 (82%).
Events out: 112 -> 108. No HARD_IMPACT or TRAP appears because every logged event was 5 g or more with a swing.

## Same classifier at the old 150 ms (for comparison)
Both runs: true KICK 39 KICK / 8 PASS; true PASS 12 KICK / 53 PASS; 92/112 (82%); nothing merged. Run 1 32/42, Run 2 60/70.

## The 4 events merged away at 700 ms
| run | time | peak | gyro | truth | partner (kept) |
|---|---|---|---|---|---|
| R1K | 17.3 s | 5.16 g | 605 | kick | 12.04 g kick, 0.56 s later |
| R1P | 46.5 s | 5.49 g | 825 | pass | 9.40 g, 0.43 s later |
| R1P | 65.0 s | 6.08 g | 784 | pass | 6.90 g, 0.58 s later |
| R1P | 101.5 s | 5.79 g | 759 | pass | 10.79 g, 0.42 s later |

## Caveats
- The classifier was tuned on these same events, so the 82% is in-sample (the old code's 60% is the honest field number).
- Truth comes from the `wrong` flags, which can't tell a mislabel from a duplicate. The R1K merge above was flagged wrong, so it counts as a "true kick" that vanished; it is really a duplicate of the 12 g kick next to it.
- Each logged event is replayed as an isolated spike (peak g and gyro only). This tests the merge window and class rule on real numbers, not the peak finder on real waveforms.
- Only events of 5 g or more were logged, so the soft zone (3.5 to 5 g, TRAP) is not represented.
- Gaps of 1.08 to 2.0 s that look like double counts (R1K 29.7 s, R1P 208 s, 227.7 s, 229.7 s, R2K 62.4 s and 63.7 s) are not merged. Widening to 2 s would also merge real back-to-back touches, so I left them.
