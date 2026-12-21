# tower — provenance

GENERATED CAMPAIGN. `scen/`, `pix/`, `campaign.yaml` and `icon.png` are
regenerated wholesale by `tools/tower_mapgen`
(`scripts/generate_tower_campaign.sh`) — do not hand-edit them; port
changes into the generator. Every generated scen carries the
`SCEN_TYPE_GENERATED` bit in its `.fss` header (the level editor warns on
open), and the CI `campaign-drift` job reruns the generator and fails on
any diff. (Tower floors above the Gate are generated at runtime, not
committed here.)

This file is repo documentation: `scripts/make_glad.py` excludes README.md
from the composed `.glad` archive.

## Calibration of the floors of several storeys (2026-12-21)

A floor of several storeys is a mission: its first storey is the entry
level and each storey above it an interior level that sleeps until one of
the company climbs to it (docs/multi-level-design.md). The tower's
calibration measure (`tests/unit/test_tower_calibration.cpp`, the stand-in
crew of eight at crew(f) = 1 + f/4, Gameplay Fixes and New Specials on,
forty layout seeds, the crew standing at tick 600) against the game
before missions, when the storeys were floors of one map:

| floor | storeys | before missions | now |
|---|---|---|---|
| 1 | 1 | 7.25 (0.12) | 7.25 (0.12), seed for seed the same |
| 5 | 2 | 1.25 (0.40) | 4.55 (0.50) |
| 10 | 1 on 23 layouts | 0.96 (0.46) | 0.96 (0.46), seed for seed the same |
| 10 | 2 on 17 layouts | 0.41 (0.29) | 3.29 (0.63) |
| 15 | 2 | 1.15 (0.30) | 2.92 (0.46) |
| 20 | 3 | 0.00 | 0.20 (0.11) |

(The error of the mean in parentheses.) Every floor of several storeys
reads easier: the storeys above the first sleep until the crew climbs to
them, so their foes no longer come down to it from the first tick. The
generator's numbers are unchanged; nothing was raised for it.
