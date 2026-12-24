# concept — provenance

GENERATED CAMPAIGN. `scen/`, `pix/`, `campaign.yaml` and `icon.png` are
regenerated wholesale by `tools/concept_mapgen`
(`scripts/generate_concept_campaign.sh`) — do not hand-edit them; port
changes into the generator. Every generated scen carries the
`SCEN_TYPE_GENERATED` bit in its `.fss` header (the level editor warns on
open), and the CI `campaign-drift` job reruns the generator and fails on
any diff.

The five demos (600-604) are missions of two levels each: the entry level
keeps the demo's number and the other level is its interior level
1000 + 10 * number + 1 (7001, 7011, 7021, 7031, 7041), which the level
picker does not list. The Ninefold Court (605) is a level alone.

`packs/` is hand-authored — edit freely. The generator reads it (staged
for the self-checks) but never rewrites it. Besides the Ninefold Court's
fight script it carries `scripts/clinic.lua`, a capture rig on level 600
fenced on the campaign var `clinic`: unset (the default) Stairs plays exactly
as generated, and `clinic=1` stages the low-magic cleric scene that
`scripts/media/capture_pr292_cleric_clinic.sh` films.

Dev-only: composed into `build/<preset>/builtin-dev/concept.glad` for tests,
tooling and screenshots; never installed, packaged or preloaded into the web
build (#240).

This file is repo documentation: `scripts/make_glad.py` excludes README.md
from the composed `.glad` archive.
