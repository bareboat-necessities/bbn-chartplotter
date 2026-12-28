# Scale-dependent nautical portrayal

BBN reduces optional chart detail as the view zooms out while retaining the
safety portrayal supplied by the active chart rules. The same policy applies
to prepared vector charts in flat and relief views. The independent four-level
[OSM basemap](user-guide.md#basemap) supplies geographic context outside ENC coverage. Water on that
basemap has unknown depth. Raster charts carry their symbols in the source
image, so these controls apply to vector features.

## Viewer controls

| Mode | Optional portrayal |
| --- | --- |
| `standard` | Default. Ranks eligible nautical symbols, soundings, and labels by their significance at the current view scale. |
| `overview` | Reduces optional local detail further for wide-area planning and geographic orientation. |
| `full` | Shows more eligible detail for inspection. Producer scale limits and portrayal restrictions still apply. |

Use `--declutter MODE` to choose the startup mode, or press **D** to cycle modes
in the viewer. `--symbol-density PERCENT` and `--sounding-density PERCENT`
accept 25–200, with 100 as the default. Higher percentages admit more optional
detail. Density never extends a producer or portrayal-rule limit. Mode and
density are runtime settings and use the same prepared ENC data.

```sh
chartplotter --cell US5BOSCD --declutter standard
chartplotter --cell US5BOSCD --declutter overview --symbol-density 75 --sounding-density 50
chartplotter --cell US5BOSCD --declutter full
```

Press **F9** to print visibility decisions and inspect suppressed annotations
around the pointer. Display decisions can include coverage precedence, source
and portrayal scale limits, optional compilation and semantic limits, layer and
mode settings, and collision outcomes. The displayed geometry drives graphical
picking. Use the underlying feature queries, including `chart-query`, to look
up source features when their symbols are suppressed.

## Scale and detail

The renderer's Mercator view uses projected metres per pixel. BBN estimates
ground metres per pixel at the view's center latitude by multiplying the
projected value by the cosine of latitude. The nominal chart scale denominator
is ground metres per pixel divided by 0.00028 metres. The constant is the OGC
standardized rendering pixel. Device DPI and logical pixels govern screen
layout separately. The projected scale still indexes spatial pages. [Mercator ground resolution](https://learn.microsoft.com/bingmaps/articles/bing-maps-tile-system/) · [OGC API Maps scale denominators](https://docs.ogc.org/is/20-058/20-058.pdf)

| Approximate ground resolution | Optional detail as the view zooms in |
| --- | --- |
| Above 2,000 m/px | Coastlines, major islands and inland waters, and major geographic names where encoded. |
| 500–2,000 m/px | Selected open-water hazards, routeing features, and offshore landmarks. |
| 100–500 m/px | Principal landfall lights and marks, prominent geographic features, and selected depth information. |
| 25–100 m/px | Offshore marks, coastal hazards, anchorages, and more soundings where eligible. |
| 5–25 m/px | Channel aids, leading lights, harbour entrance marks, and more local depth information. |
| 1–5 m/px | Local aids, light information, inland notice marks, and harbour infrastructure. |
| Below 1 m/px | Berth and mooring details where charted, with denser soundings. |

These bands describe BBN's intended progression. Individual features use their
own limits. Source restrictions, viewing groups, coverage, and collision checks
can change what appears within any band. Each optional feature's fallback can
take account of its type, chart usage and compilation scale, and available
attributes such as a light's nominal range or a mark's navigational role.
Where the evidence is incomplete, the policy retains uncertainty. A missing
depth over a wreck supplies no evidence of safe clearance.

| Examples of BBN fallback limits | Ground m/px at default density |
| --- | ---: |
| Major marine landfall light | 500 |
| Offshore navigation light | 150 |
| Offshore safe-water or isolated-danger buoy | 100 |
| Offshore cardinal mark | 50 |
| Marine leading light or lateral channel aid on an approach chart | 20 |
| Ordinary marine special-purpose buoy | 10 |
| Harbour lateral buoy or beacon | 5 |
| Small light or inland notice mark | 3 |
| Berth or mooring feature | 1 |

These values guide optional display when source scale metadata is missing.
Compilation scale, mode, density, and the feature's exact role also affect
eligibility. For example, a river channel has different mark spacing and light
ranges from offshore waters, so inland defaults use a different context.

| Input | Effect |
| --- | --- |
| Producer S-57 `SCAMIN` | An encoded positive denominator limits display at smaller scales. A feature with the value 50,000 passes the source check at 1:50,000 and fails it at 1:60,000. |
| Producer S-101 `scaleMinimum` | A native source limit has the same denominator direction. A converted record can retain the original S-57 value and provenance. |
| Portrayal instruction | A drawing instruction can carry its own scale restriction or apply a specified exception. Viewing groups and drawing priorities describe the portrayal independently of collision priority. |
| BBN fallback, compilation scale, and overview mode | Optional generalization uses prepared semantic metadata and the current view. Hysteresis applies to optional transitions and leaves explicit source and rule boundaries intact. |

S-57 producers may omit SCAMIN deliberately on particularly important aids and
hazards. The S-57 baseline displays eligible objects without an encoded SCAMIN
at all scales. BBN's synthesized limits are an additional display policy and
leave the source attributes intact in the feature store. NOAA's reschemed
marine ENCs standardize compilation scales across six usage bands. Inland ENC
notice marks, fairway limits, and other river features use their own applicable
rules and roles. [S-57 UOC §§2.2.6–2.2.7](https://iho.int/uploads/user/pubs/standards/s-57/S-57%20Appendix%20B.1%20Annex%20A_Ed%204.4.0_FINAL.pdf) · [S-98 §§6.1.4 and 11.8](https://iho.int/uploads/user/pubs/standards/S-98/S-98%20Ed%203.0.0_FINAL.pdf) · [NOAA ENC Design Handbook](https://www.nauticalcharts.noaa.gov/publications/docs/enc-design-handbook.pdf) · [UNECE Inland ECDIS Resolution 48](https://unece.org/DAM/trans/doc/2020/sc3/ECE-TRANS-SC3-156-Rev4e.pdf)

## Collision, soundings, and preparation

The renderer takes exact chart coverage and precedence into account before
laying out eligible symbols. Detailed fallback cells use the current view's
optional scale rules even when they fill a gap in broader chart coverage.
OpenCPN also makes chart selection and point visibility distinct decisions.
Its quilt uses intersecting coverage and overlapping scale ranges. Its vector
portrayal optionally derives additional scale limits from compilation scale.
[OpenCPN chart quilt](https://github.com/OpenCPN/OpenCPN/blob/88104e3fc5ea5ba5a715c861dd4d1f5a1afef1cc/gui/src/quilt.cpp#L1939) · [OpenCPN vector scale filtering](https://github.com/OpenCPN/OpenCPN/blob/88104e3fc5ea5ba5a715c861dd4d1f5a1afef1cc/libs/s52plib/src/s52plib.cpp#L10849)

The existing 32-pixel layout buckets check projected bounds. Standard and
Overview compact overlapping required hazard symbols as the view zooms out.
Each symbol keeps its shape, charted position, and pick target. Full mode
uses the original symbol sizes. As Standard and Overview zoom out, small
shoreline-construction and pile point symbols take up less screen space.
When rocks, wrecks and obstructions collide outside Full mode, the most
dangerous one stays: first those that dry or are awash, then those of unknown
depth, then the shallowest. A hazard gives way to another hazard only if that one
is at least as dangerous, and to any other mark only if it is required, such as a
pile or islet. The two must share more than a quarter of the smaller symbol's
width and height. On-screen controls and required text also keep their space.
Full mode draws every eligible hazard. Shoreline curves and fills use their
existing portrayal. Optional features compete by
navigational and geographic significance, with stable identities resolving
ties. Charted aids and notice marks outrank the names and symbols of fairways,
anchorages and other routeing areas. Up to 5 ground m/px, and at any scale in
Full mode, collisions never hide an eligible landfall light, offshore aid or
channel aid. On wider views these aids yield only to one another. A hazard
beside an aid keeps its symbol and depth.
Body symbols retain their charted positions, and eligible captions can
try nearby positions. Linked symbols and geometry use the primary feature's
visibility, with supplementary information able to appear at closer scales. A
sector can extend into the viewport when its controlling light is outside the
symbol search area. Prepared controller metadata supplies its anchor and scale
rules. A linked supporting mark still needs a resolved eligible association.
Accepted rays with a length on the map paint in chart order, so higher chart
coverage masks their crossings. Drawing priority controls the paint order of accepted
symbols. [S-100 Part 9a drawing instructions](https://iho.int/uploads/user/pubs/standards/s-100/S-100_5.2.0_Final_Clean.pdf) · [S-98 Appendix E](https://iho.int/uploads/user/pubs/standards/S-98/S-98%20Ed%203.0.0_FINAL.pdf)

The rings of major lights, sector arcs and short sector legs have the size the
S-101 catalogue gives in display millimetres: 26 mm for the ring of a major
light, about 98 logical pixels. They keep that size at every zoom level up to
the chart's compilation scale. Wider views shrink them with the scale to at
least 45 percent, so a ring stays recognizable for as long as its light is
shown. NOAA's ENC display service also draws rings at a fixed screen size and
shrinks them, with every symbol, when a cell is shown beyond its scale.
Directional light lines and sector legs with an encoded length keep their
length on the map.

Where lights crowd each other, as on the Overview and General charts of Europe,
their rings and sectors become smaller. Beyond 12.5 ground m/px the radius of a
ring is at most 30 percent of the distance to the nearest other light with a
ring or sectors. Records within 25 m of each other count as one light. The smallest radius falls gradually from the full size to 16
logical pixels at 100 m/px. An isolated light keeps its full ring, and approach
and harbour views keep every sector at the catalogue size. Lights just outside
the view count too, so panning does not change the size of a ring. The line
itself never becomes thinner than 60 percent.

Rings and sectors paint above every other chart symbol, with smooth edges on
every GPU. Where a ring crosses a symbol, inspecting that point selects the
symbol first. Over terrain they belong to the **Buoys and lighthouses** layer
and appear with their light.

A finer chart normally hides every mark of the coarser charts below it. Major
lights and offshore aids are the exception once the finer chart is shown beyond
their `SCAMIN`. If it has the same aid within two pixels and only that limit
hides it, the coarser chart's own copy is drawn instead, under its own limits
and above the finer chart. Boston Light, for example, ends at 1:119,999 on the
approach chart and continues to 1:999,999 from the coastal chart. An aid that
the finer chart does not have stays hidden, and community charts never stand in
for official ones.

Soundings are spatially distributed using a geographically anchored selection
grid. Standard and Overview increase the spacing as the view zooms out.
Catalogue depth readouts on hazard symbols compete for space as complete
labels in these modes, independently of their hazard markers. They can cross
hazard and aid symbols and take precedence over soundings and, below 500 m per
pixel, over area names. Each sounding
cell contributes its least depth and can also contribute one
distinct producer-identified shoal. If their labels collide, the shallower
observation takes priority. For S-57, `EXPSOU=2` identifies a sounding shallower
than the surrounding depth area. When a producer omits that attribute, the
grid relies on the original depths. It keeps original locations and depth
values, and the display still converts units as requested. Route, obstruction,
clearance, and depth queries use the complete chart records. Display selection
uses the producer's depth-area attributes and local depth minima. S-4 describes
separate triangle and edge tests for validating compiled charts. [S-57 UOC §5.3](https://iho.int/uploads/user/pubs/standards/s-57/S-57%20Appendix%20B.1%20Annex%20A_Ed%204.4.0_FINAL.pdf) · [IHO S-4 B-410](https://iho.int/uploads/user/pubs/standards/s-4/S4_V4-9-0_March_2021.pdf#page=199) · [NOAA sounding validation study](https://repository.library.noaa.gov/view/noaa/64447)

Preparation records compact visibility metadata beside prepared feature ranges.
Panning, zooming, rotating, tilting, and changing optional density reuse the
prepared pages. Opening an older mesh first prepares the current cache format.
The renderer checks tile scale before projecting annotation bounds. In Standard
and Overview, layout can bypass a fully optional tile when all its ranges are
outside their visibility limits. Layout uses prepared metadata without
per-frame SQLite feature queries. The existing viewport and resource budgets
govern disk paging. A tile can contain a mixture of visible and suppressed
geometry, and Vulkan buffers are uploaded per tile. SQLite remains available
for source inspection and navigation queries.

## Safety and validation

The optional portrayal controls preserve operational overlays and applicable
conditional safety symbols. Displayed isolated-danger rules consider the
selected safety contour and surrounding water. Generalization can omit optional
symbols and soundings from the display. Use the relevant chart at an appropriate
scale and inspect source data when planning or checking clearance. BBN's
portrayal modes are chartplotter features. ECDIS and Inland ECDIS type approval
requires separate equipment and standards testing. [IHO S-52 §3.2.2](https://iho.int/uploads/user/pubs/standards/s-52/S-52%20Edition%206.1.1%20-%20June%202015.pdf) · [IHO S-100 standards in force](https://iho.int/en/s-100-standards-in-force-0)

See [scale portrayal validation](scale-portrayal-validation.md) for the matched
capture procedure, dataset provenance, and benchmark conventions.
