# Passage planning architecture

A headless application starts the same Engine as the viewer. Configure
the cache and installed pack directory in EngineOptions. The storage service
provides the local feature database and registered pack roots. No rendering
surface or separate routing daemon is involved.

1. Routing resolves a [vessel](vessel-profiles.md), checks the request and
   schedules a cancellable worker. A completed operation can still report
   an unverified passage. Check `hasValidatedRoute()`.
2. Queries read the intersecting chart records and resolve spatial metadata.
   [Depth](depth-evidence.md) and [span](bridge-clearance.md) evidence can
   reject an endpoint before a graph is constructed.
3. For a long leg, a [rough course](pathfinding.md#long-detours) shows where to
   look. Search projects the local region, builds a vessel-specific water mask
   and proposes waypoint sequences. Each [vector pack](routing-packs.md) includes a routing index. Search can reuse
   [triangle connectivity](navigation-graph.md) and simplified outlines or
   derive geometry from the chart when a hint is unavailable.
4. Each sequence is checked independently against original geometries and
   continuous coverage. A geographic forecast adds a check for each leg at
   its computed arrival. Keep the source revision with the result.
5. The application selects a candidate, can inspect its legs and can request
   [revalidation](route-validation.md). No calculation replaces an active
   voyage or engages a steering system.

Consult [search behavior](pathfinding.md), [SQLite storage](sqlite-storage.md),
[installation](routing-packs.md) and [limits](limitations.md) before deploying.
