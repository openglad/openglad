# westlands — provenance

GENERATED CAMPAIGN. `scen/`, `pix/`, `campaign.yaml` and `icon.png` are
regenerated wholesale by `tools/westlands_mapgen`
(`scripts/generate_westlands_campaign.sh`) — do not hand-edit them; port
changes into the generator. Every generated scen carries the
`SCEN_TYPE_GENERATED` bit in its `.fss` header (the level editor warns on
open), and the CI `campaign-drift` job reruns the generator and fails on
any diff.

Thirteen missions (4, 6, 7, 8, 9, 10, 12, 14, 15, 16, 17, 22 and 24) are
stacks of levels joined by stairs (docs/multi-level-design.md): the level
the crew enters keeps the mission's number (`scen<N>.fss`, grid
`scen<NNNN>.png`), and its interior levels are numbered
`1000 + 10 * N + k` (`scen1061.fss` is the first interior level of mission
6). The other thirteen missions are one level each.

This file is repo documentation: `scripts/make_glad.py` excludes README.md
from the composed `.glad` archive.

`packs/westlands.fire/` is HAND-AUTHORED (The Company Fire — the scripted
camp, quartermaster and decision consequences): `export_campaign_tree`
never touches `packs/`, and the generator stages it into its self-checked
package via `og::toolexport::stage_pack_tree`. See that pack's README.
