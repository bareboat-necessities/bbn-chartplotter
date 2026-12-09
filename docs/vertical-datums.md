# Vertical datums in shaded relief

Shaded relief fuses ENC soundings and depth areas, NOAA ETOPO 2022 and USGS
3DEP. Each source measures height from its own zero: ENC depths from the
chart's sounding datum (MLLW in US charts), ETOPO from the EGM2008 geoid,
3DEP from NAVD 88. In New York Harbor the zero of MLLW lies about 0.85 m
below NAVD 88 and 1.2 m below EGM2008; near Boston it lies about 1.7 m below
NAVD 88. Elevations from several sources are moved into one datum before
they are combined. A source that cannot be moved is left out, never
assumed to be in the same datum.

All elevations are metres, positive up.

## The datum of each source

| Source | Vertical datum | Read from |
| --- | --- | --- |
| ENC soundings, depth contours, depth areas, least depths, drying heights | The chart's sounding datum | `DSPM_SDAT` in the cell's DSPM record, or `VERDAT` of an `M_SDAT` area where it differs. Without `DSPM_SDAT`, `M_SDAT` areas name the cell's datum only if they cover all of its data (`M_COVR`); elsewhere it is unknown. `VDAT` (the height datum for land features) is never used for depths. |
| ENC depth grid (prepared from the cell's soundings and depth areas) | The cell's sounding datum | As above. When `M_SDAT` areas give a cell more than one sounding datum, its blended grid has an unknown datum; its soundings and contours keep their own. |
| NOAA ETOPO 2022 | EGM2008 | The GeoTIFF's metadata must name ETOPO 2022 and EGM2008 heights. Otherwise the tile's datum is unknown. |
| USGS 3DEP | NAVD 88 in the conterminous US | The `VerticalDatum` that the 3DEP ImageServer reports for the tile, saved beside it as a `.vdatum` file. A tile without that answer has an unknown datum; the loader asks again later. |

The horizontal coordinate system never implies a vertical datum. Unit
conversion (for example from feet), scale and offset factors, and the sign change
from depth to elevation are applied when a raster or an S-57 value is read.
They are not datum transformations.

## The target datum of a tile

Each relief tile is built in one datum, its frame:

1. the sounding datum of the finest ENC cell over the tile whose datum is
   known;
2. otherwise the datum of the finest ENC cell, even when it is unknown, so
   its charted relief still shows (no other source can join it);
3. otherwise EGM2008, the datum of ETOPO.

A tile waits for every ENC cell that intersects it before its mesh is built,
so a cell that finishes later never changes the frame of a visible mesh.
A mesh built in a frame or with a datum model that the tile's inputs no
longer use is withdrawn until its replacement is ready, so one tile never
shows relief from two frames. Neighbouring tiles can have different frames
when their finest charts differ; the window title then lists each.

## Transformations

A separation grid gives, at each node of a latitude/longitude lattice, the
height of each surface's zero in one pivot datum (NAVD 88). For a source
datum S and a target datum T at the same position:

    z_T = z_S + zero_S - zero_T

Example: a sounding of −10 m (10 m deep) below a source zero that lies 2 m
above the chart's zero becomes −8 m in the chart datum.

Separations are interpolated bilinearly, and only from nodes where every
contributing surface is defined. Every source is transformed at its own
sample positions before interpolation, gradients, fusion or smoothing.
Soundings and other ENC controls are transformed one by one at their own
positions. Whether a regional or land-DEM sample counts as land or as seabed
is decided by its sign in its own datum, which no transformation changes: a
regional sample 0.5 m below its zero stays seabed where the chart's zero lies
1.5 m lower, and is drawn at +1.0 m.

### Built-in grids

The grids in `data/datum` are compiled into the chartplotter. They come from
the NOAA VDatum web API (GEOID18, NAD83(2011) horizontal frame), sampled
every 1/20° (1/30° for Frenchman Bay):

| Grid | Area | Surfaces |
| --- | --- | --- |
| `new-york-bight` | 74.6°W–71.8°W, 39.8°N–41.6°N | MLLW (S-57 VERDAT 12), EGM2008 |
| `massachusetts-bay` | 71.3°W–69.8°W, 41.5°N–43.0°N | MLLW, EGM2008 |
| `frenchman-bay` | 68.5°W–67.97°W, 44.15°N–44.55°N | MLLW, EGM2008 |

These relations are supported in those areas: MLLW, NAVD 88 and EGM2008 to
one another. There is no constant MSL→MLLW offset and no fallback grid
anywhere else.

Tidal datums exist only over water. So that land heights near the coast can
be expressed in the chart datum, the MLLW surface is carried across land
from neighbouring water nodes, one ring of nodes at a time. Each such node is
marked as continued, and its uncertainty grows by 0.1 m per ring. Mesh
provenance records which sources used continued separations.

### Accuracy

At random water points the grids reproduce VDatum to within 0.004 m
(Massachusetts Bay) and 0.009 m (New York Bight) for MLLW, and 0.03 m for
EGM2008, which is sampled on every fourth node. Against CO-OPS published
station datums (MLLW relative to NAVD 88, epoch 1983–2001), checked in
`relief-datum-tests`:

| Station | CO-OPS | Grid | Difference |
| --- | --- | --- | --- |
| 8443970 Boston | −1.678 m | −1.679 m | −0.001 m |
| 8518750 The Battery | −0.846 m | −0.876 m | −0.030 m |
| 8531680 Sandy Hook | −0.858 m | −0.857 m | +0.001 m |
| 8516945 Kings Point | −1.282 m | −1.255 m | +0.027 m |
| 8510560 Montauk | −0.478 m | −0.488 m | −0.010 m |
| 8447930 Woods Hole | −0.415 m | −0.517 m | −0.102 m |

Woods Hole lies in a passage where the tidal range changes over a few
kilometres, finer than the grid spacing. Expect errors of that size in
narrow passages.

## When no transformation applies

A source is left out of a tile's fusion, without any offset taken in its
place, when:

- its datum is unknown or undocumented;
- no grid holds both its datum and the tile's frame at its position
  (for example anywhere outside the three grids, or for a datum the grids
  do not carry);
- the grid has no value at its position.

The rest of the tile still uses every source that can be transformed, and
ENC relief stays in place: charted land and water polygons, the shoreline,
and soundings and depth grids in the frame's datum. Where no usable source
remains, that part of the tile has no relief surface, and the flat chart
shows there instead. This includes charted water whose seabed only a
left-out source had: drawn at zero it would read as ground at the sounding
datum. (Charted water that no source has a depth for at all, such as a
narrow channel where a coarse grid reports land, is still drawn at the
shoreline's zero, as before.) Soundings, least depths and drying heights
that fall in such a hole are left out with it and counted against their
chart, even when they are in the frame's datum: the mesh has no seabed
there to carry them, and the flat chart still shows them. A source that the
grid covers only in part contributes where the grid applies. A left-out source does not shape the
surface through the curvature guidance either.

Because a tile takes the sounding datum of any ENC cell whose bounds reach
it, a coarse overview cell can put a mostly inland tile in a tidal datum.
Beyond the grids that tile then loses ETOPO, and its land is drawn flat.
Choosing the frame from where a cell actually charts water would avoid this.

The window title shows the frame and, when needed, the tiles that lost a
source, for example `Relief datum MLLW; elevation omitted where no datum
model applies (3 tiles)`. `--prepare-only` with a relief tilt prints the
same text and names the sources left out.

## Observations stay distinct

ENC soundings, depth contours, depth-area ranges, least depths (`VALSOU`)
and drying heights remain separate observations, each with the datum of the
cell and area it came from. Their values are transformed and used as
constraints at their charted positions; they are never replaced by
interpolated or regional values.

## Shoreline, physical and drawn elevations

A relief vertex carries two heights:

- **physical**: the elevation in the tile's frame, after the datum
  transformation;
- **drawn**: the height the renderer shows. It equals the physical height
  everywhere except along the charted shoreline.

The charted shoreline (where ENC land meets ENC water) is drawn at zero, a
presentation convention so that the coastline reads as a clean edge. Land
within one mesh step of the shoreline tapers to it. This changes only drawn
heights: the shoreline's position is the ENC's, physical heights keep the
transformed source values, and soundings, drying heights and least depths
are not altered by it. The datum transformation never moves the
shoreline horizontally, and tide is not applied. Elevation exaggeration
applies to drawn heights when rendering.

## Caches

The identity of a prepared ENC cell is the fingerprint of its source files,
which changes with every new edition or update. The identity of a relief mesh includes the tile and its level of
detail, every raster's identity and datum, every ENC cell's identity and
sounding datums, the frame, and the grid model's identity: each grid's name,
version and a digest of its contents. Changing a grid therefore rebuilds the
affected meshes. In memory, a mesh built for an earlier datum model is not
shown once the model changes, and work started for it is discarded.

The cache layouts carry versions (`relief-enc-v7`, `relief-mesh-v3`).
Entries of earlier versions are no longer read and are pruned with other
unused cache entries. Downloaded ENC ZIPs and elevation tiles are kept.

## Offline use

The grids are embedded at build time (`cmake/embed_datum_grids.cmake`), so
datum transformations need no network. The VDatum service is never called
while preparing or drawing relief. The 3DEP vertical datum is asked for with each
tile's download and kept beside it; offline, a tile without it is left out.

## Building and checking grids

`tools/vdatum_grid.py` builds a grid from the VDatum web API and checks it.
It needs network access and is not used by the chartplotter itself:

    python3 tools/vdatum_grid.py build new-york-bight
    python3 tools/vdatum_grid.py validate data/datum/new-york-bight.vgrid --points 20
    python3 tools/vdatum_grid.py stations data/datum/new-york-bight.vgrid 8518750 8531680

`build` keeps every response in a resumable journal and sends requests one
at a time.

### Grid format

A grid is UTF-8 text:

    BBN-VERTICAL-SEPARATION-GRID 1
    name new-york-bight
    title New York Bight, ...
    model NOAA VDatum web API, ...
    model-version vdatumweb-api geoid=geoid18 fetched=2026-12-09
    pivot NAVD88
    west -74.6
    south 39.8
    east -71.8
    north 41.6
    columns 57
    rows 37
    surface egm2008 EGM2008 geodetic
    surface mllw S57:12 tidal
    # comments
    data
    <rows × columns lines: west to east, then north to south>

Each data line lists, for every surface in order, the pivot height of the
surface's zero and its one-sigma uncertainty in metres; `nan` marks no
value. A `tidal` surface is continued across land as described above.
Where grids overlap, they are consulted in name order, so the result does
not depend on the order they were loaded in. A repeated grid name is
rejected.
