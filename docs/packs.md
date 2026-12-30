# Installing prepared charts

Use **Ctrl+K**, **Layers → Packs**, or **Packs** in the expanded status bar. These open the same chart screens as Setup. Choose **Browse catalogue** to choose a region or **Import from files** to use charts on this device. From the chart, **Current view**, **Center** and **Boat** narrow the list. **Boat** needs a current position.

The selection always includes the world basemap. For a CLI download, add `--with-shapes` to include it. Turn on **3D relief** to add matching terrain automatically. Tap **i** for a coverage map and the size of a chart. **Selected charts** lists everything with the space that it needs. Then tap **Download**. Use **Hide** or **Ctrl+K** to return to your chart while installation continues. Reopen **Packs** to see progress. If a transfer stops, **Retry** reuses verified files. **Cancel** also works while a chart is unpacking. It keeps the downloaded files, and **Retry** unpacks them again.

Your installed charts are listed on the **Charts** page. Choose one to verify it or remove it.

To get newer revisions of installed charts, tap **Check for updates** on that page. Charts with a newer revision move to the top of the list. **Update all** shows the size and replaces them all, including the world basemap. To replace one chart only, tap it and choose **Update**. In the catalogue, a tile with the same name does the same. The check runs only when you ask for it. The charts stay in use until the new revision has been verified.

Prepared packs are published for NOAA, Japan, Australia and Europe, each with matching 3D relief. Worldwide shorelines, worldwide relief and tide stations have packs of their own. The Brazil and Peru packs contain instructions only, and Chartplotter fetches those charts from the providers. The [pack repository](https://github.com/bareboat-necessities/bbn-charts-packs) shows the coverage. The packs are unofficial evaluation data. Ordinary chart downloads and local preparation remain available.

The panel and CLI read the [v5 catalogue](https://github.com/bareboat-necessities/bbn-charts-packs/releases/download/catalog-v5/catalog.json) from GitHub Releases. New regions for supported NOAA and OSEA readers appear on the next online refresh. Use `--list-pack-regions` for current names. USB installation and offline startup use the same manifest rules without a catalogue request.

Setup and the pack panel display known region and pack names in the selected language. Search in setup also matches the original catalogue title and stable pack ID. New products keep their publisher titles until a translation is available.

For the Polish Baltic coast, select `osea-europe-north-sea` for Świnoujście and Szczecin and `osea-europe-straits` for Gdynia and Gdańsk. The regional boundaries pass between ports. In offline mode BBN clips shared OSEA charts to the combined footprints of the installed packs supplying that cell. A region can include locations with only overview or general charts. Approach (B4) and Harbor (B5) require a published detail tile at that location.

Install `world-3d` for global coverage and for areas without usable regional chart data. Its finest grid is zoom 9. Finer views reuse that grid in memory.

## Pack compatibility

The [installer](../src/packs/manager.cpp) checks Pack v5 manifests for `bbn-cache-5`, portable little-endian data, four feature shards and four depth shades. The same files serve Linux amd64, Linux arm64 and Windows x64. Download a current revision if the installer rejects an older format.

| Vector pack data | Required format | Purpose |
| --- | --- | --- |
| `chart-inventory.sqlite` | Schema 5 | Selects active chart generations |
| `features.sqlite` and parts 0–3 | Schema 11 | Stores original vector features and geometry |
| Prepared meshes | `enc-pages-18` | Draws the standard portrayal |
| `routing.sqlite` | Schema 5, optional | [Routing geometry references](routing/sqlite-storage.md) for earlier versions |
| `depths.sqlite` | Schema 5 | Locates [chart depths for regional relief](terrain-architecture.md#regional-chart-depths-in-pack-v5) |

Keep these files together. The indexes refer back to chart features. The chart works without a 3D pack, and installing relief alone cannot supply routing evidence. The [writable feature cache](feature-storage.md#format-and-rebuild) has separate compatibility rules.

## NOAA agreement

For a new NOAA vector installation or a pack that lists NOAA ENC input, Chartplotter displays the [NOAA ENC User Agreement](https://charts.noaa.gov/ENCs/Agreement.shtml) and identifies [NOAA's original download site](https://charts.noaa.gov/ENCs/ENCs.shtml). The agreement is bundled for offline USB use. Read all pages and choose **I accept the NOAA ENC terms** to proceed, or close the page to leave without installing. The viewer profile keeps your acceptance with its date. Setup and the chart screens ask again only when the text of the terms changes. The gear on the Charts page of Setup shows the terms at any time. The CLI prints the terms, names the packs and asks before transferring any volumes. Type `yes` to agree. A script without a terminal gets status 3 instead, and `--accept-noaa-enc` agrees in advance. The check applies to NOAA vector packs and any manifest that declares a `noaa` source, including derived relief. Use `--dry-run` to see which selected packs require it. On the command line, acceptance covers that operation only. BBN checks the manifest's NOAA agreement URL and SHA-256 against the bundled display text before transferring or extracting any volume. An unknown edition of the terms requires an updated reader. The same gate covers NOAA-derived terrain and mixed installation batches. Public release assets are transport containers. Read and accept NOAA's agreement before extracting or otherwise using the NOAA data, including outside BBN. Keep the source and licence notices with every copy. Planning, verification and removal do not require acceptance. NOAA tide and current products have separate terms.

BBN's regional selections and derived display are unofficial. They do not meet federal chart carriage requirements. Source surveys can be decades old. Check editions and corrections directly with NOAA. Never rely on this display for navigation or safety at sea.

## Planning a trip

```sh
chartplotter --list-packs
chartplotter --list-pack-regions
chartplotter --pack-info osea-japan
chartplotter --download-pack-region japan --with-3d --with-shapes --with-tides-currents --dry-run
chartplotter --download-pack-region japan --with-3d --with-shapes --with-tides-currents
chartplotter
```

Pack commands install and exit. They do not open the viewer. At the end they print the command that opens the new charts at a main port of the region. On the first interactive launch, complete [Setup](setup.md). Use the printed command to open that region even if your profile has a different starting view.

### Optional downloads

- `--with-3d` installs the matching relief. Tilt the chart above 60 degrees to see it, or start with `--relief-mode exploration`.
- `--with-shapes` installs the worldwide shorelines for the areas between and around the charts.
- `--with-tides-currents` installs the station data. Press **Ctrl+T** for tides and **Ctrl+C** for currents.

You can also use these options alone, for example `chartplotter --with-3d` to add relief for the packs that are already installed.

The viewer uses installed charts in all three [network modes](user-guide.md#first-launch-and-network-access). Online mode also allows separate provider downloads. Use `--check-pack-updates` to check for new pack revisions.

On a 4 GB Raspberry Pi, start with the region you need. A fast USB SSD or NVMe drive gives room for both the current version and its replacement. Check the dry run before using a microSD card. Allow additional room for filesystem overhead, provider downloads and alternative portrayals.

Chartplotter downloads up to four volumes at once across all selected prepared packs. It extracts and activates one pack at a time while transfers continue. If no pack is complete yet, it unpacks one while its volumes arrive and prints `Unpacking` with the name. Each volume must still match its SHA-256 digest before the pack activates. If a volume is damaged, the installer transfers that volume again and starts the extraction over from the checked files. Databases are checked as they are extracted. The installer prints `Checking` during the final layout checks and `Saving` while it waits for the storage device. On Linux, the registry changes only after the extracted files have reached the device. Provider imports run separately after the prepared packs.

The dry run estimates additional temporary space for up to five archives, including the pack being installed. It subtracts existing partial files. Previous revisions already occupy disk space and remain available until pruning. If a transfer stops, retry to reuse checked volumes and request the missing bytes where the server supports ranges. Chartplotter checks the saved bytes again and restarts a volume if necessary. If extraction or registration fails, retrying reuses the archive or verifies a completed revision on disk. An unsuccessful optional pack leaves independent installations intact.

```sh
chartplotter --download-packs-osea-europe --with-3d --with-shapes --with-tides-currents
chartplotter --download-pack noaa-east --with-3d --with-shapes --with-tides-currents
chartplotter --download-pack noaa-gulf --with-3d --with-shapes --with-tides-currents
chartplotter --download-pack noaa-west --with-3d
chartplotter --download-pack noaa-north --with-3d
chartplotter --download-pack world-3d
chartplotter --download-pack world-shapes --with-3d
chartplotter --download-pack brazil-raster --download-pack peru-raster --with-3d --with-shapes --with-tides-currents
chartplotter --download-packs-radius -74.0445,40.6892,150 --dry-run
chartplotter --download-packs-bbox 3,51,8,54 --dry-run
```

If one pack of a batch fails, the others still install. The last line names the failed ones. Run the same command again to retry them.

The radius is in nautical miles. The CLI intersects the catalogue polygons with the requested box or spherical radius, including shared boundaries and excluding holes. A box with west greater than east crosses the date line. Radius checks include contacts within one metre. Brazil and Peru fetch original charts directly from the providers and prepare them once. Direct acquisition needs network access. The November 2025 Brazil archive has 550 supported chart IDs covering 616 panel footprints. Six other sheets lack a supported horizontal datum and stay outside the geographic index. Installation and offline verification check every indexed Brazil and Peru ID. Additional live Peru sheets can supplement the 104 indexed charts. A missing size estimate for a virtual pack means the transfer size is unknown. The dry run budgets at least 560 MiB for Brazil and 336 MiB for Peru. Brazil also reserves room for the original snapshot and a staging copy on filesystems without hard links. These estimates allow for the pilot inventories and may change as providers update their charts.

The Brazil pack installer streams the snapshot with a 16 MiB XZ decoder budget. It keeps the downloaded snapshot during an interrupted import and removes its private copy after reopening all indexed charts. Ordinary Brazil provider downloads stay in the writable cache. At activation BBN records a local SHA-256 digest of the raster generation manifests and chart members. Offline verification reads those files again and detects missing or altered panels. This local check detects changes since installation. It cannot establish the accuracy or currency of the provider’s charts.

## Use packs only

Start the viewer with `--packs-only` if you want downloads only when you install a pack, for example on a metered connection.

```sh
chartplotter --packs-only
```

The viewer then works as with `--offline`. It fetches no charts, NOAA tiles, terrain, basemaps, tides or currents while you move around. Two actions can still use the network.

- The pack panel lists, installs and updates packs. The Brazil and Peru packs hold no charts of their own, so the installer fetches all their charts from the providers at once. Nothing is left to download later.
- The [Setup Wizard](setup.md) prepares the IHO S-101 portrayal catalogue during installation. Normal packs-only browsing uses local symbols.

Data already in the cache stays visible. Install `world-shapes`, `world-3d` and `tides-currents` for the parts that the viewer otherwise downloads by itself. Pack commands accept the option too and repeat it in the command that they print at the end. It cannot be combined with `--offline` or `--refresh`.

## USB and offline use

Keep the trusted release manifest and all numbered volumes together. A standalone volume alone is insufficient. Place the [official IHO catalogue](https://registry.iho.int/cmm/downLoad.do?idx=1138) beside the manifest as `Signed101_PC_2.1.0.zip` when the destination has no cached symbols and you have rights to use it. The expected SHA-256 is `33cd0ac8bb883eb4484ab8c7e538f6701247e28ce02abd45326d50412bbbce6c`. Online installation can acquire it directly. This is a shared symbol dependency. Creating the initial palette atlases is separate from feature ingestion and chart mesh preparation.

If the symbol catalogue is missing, put the file beside the manifest and retry the same command. Chartplotter checks the symbols before extracting any pack in the batch. If a previous installation already finished extraction and stopped before activation, the retry verifies those files in place. Keep the original manifest and volumes until verification succeeds.

```sh
chartplotter --offline --install-pack /media/usb/osea-japan.manifest.json
chartplotter --offline --install-pack-dir /media/usb/bbn-packs
chartplotter --offline --verify-packs
chartplotter --offline
```

By default BBN stores revisions inside the cache under `packs`. Use the same custom root for installation and viewing. Move the whole directory including `registry.sqlite` with the viewer closed. Keep the ordinary cache for symbols, local updates and non-default styles.

```powershell
chartplotter.exe --packs-dir E:\BBN\Packs --install-pack-dir F:\BBN\USB
chartplotter.exe --packs-dir E:\BBN\Packs --offline
```

```sh
chartplotter --packs-dir /mnt/nvme/bbn-packs --download-pack osea-japan
chartplotter --packs-dir /mnt/nvme/bbn-packs --offline
```

## Maintenance

```sh
chartplotter --pack-status
chartplotter --check-pack-updates
chartplotter --update-pack osea-japan
chartplotter --verify-pack osea-japan
chartplotter --update-packs
chartplotter --prune-packs
chartplotter --remove-pack osea-japan
```

`--check-pack-updates` lists the installed packs that have a newer revision. `--update-packs` updates all of them and `--update-pack` a single one. A pack that is no longer published keeps its installed revision, and so do station data if the published predictions have expired. `--update-packs` names these packs and goes on with the others.

An update activates only after verification. Rerun a failed operation to reuse downloaded bytes. After an update on the command line, the replaced revisions stay on disk until `--prune-packs`, because a viewer can still have them open. The command tells how much space they take. An update from the viewer or Setup deletes them itself. It leaves the ones that the chart still shows, and the next start of the viewer deletes those. Removal unregisters the selection and attempts to remove its retired files. Close active readers and retry pruning if a lease is busy. Other selections such as matching 3D terrain are independent.

Before activating a terrain revision, BBN checks its SQLite format, generation key, index digest, unique tile coordinates and tile count at every zoom. Each child tile must have a continuous chain of parents back to the world overview. A failed check leaves the previous revision active. Terrain workers share one read-only copy of the row ranges and keep at most two private SQLite readers per worker.

Four depth shades are the default. Explicit `--depth-shades 4` shares that mesh. A different safety profile, symbol layout or `--depth-shades 2` can create a local variant. Keep the four feature shards and their routing database intact. Never copy individual databases into a different writable cache.

Fonts on your device can change the symbol layout even with the same IHO catalogue. In that case the first view takes longer because Chartplotter builds a local mesh from the pack’s feature records. Later views reuse it. OpenSeaMap packs require the IHO symbols. To restore missing symbols, run `chartplotter --prepare-catalogue` online with the same cache directory and restart the viewer. You can also repeat the vector pack installation to check the symbols without downloading the pack again.

Use approved charts for navigation. Check data dates and local notices. OSEA coverage and modeled contours can be incomplete. EMODnet terrain is for visualization only. Do not use it for navigation or safety at sea.

## Offline tides and currents

Install the station data once, then query a location offline. This example uses Honolulu.

```sh
chartplotter --download-pack tides-currents
chartplotter --offline --prepare-tides --hydro-region=-157.90,21.28,-157.83,21.34
chartplotter --offline
```

The pack uses the free NOAA-derived XTide database. Chartplotter evaluates the harmonic terms for the requested dates. There is no 90-day forecast to renew. Check for new data with `--check-pack-updates` and install a new edition with `--update-pack tides-currents`.

Subordinate stations supply corrected events only. A missing prediction does not mean slack water. The pack excludes Canadian IWLS predictions and live observations. See [tides and currents](tides-and-currents.md) for controls and limitations. Use these data only for evaluation. Do not use them for navigation.

## Worldwide relief

`world-3d` is a standalone global elevation and bathymetry base. It also appears alongside `world-shapes` in the pack manager. Install either one independently or use the combined download. The two raster providers do not have dedicated terrain downloads.

| Detail | Target display scale denominator | Maximum base zoom |
| --- | --- | ---: |
| Low | Above 50,000,000 | 3 |
| Medium | Above 2,000,000 through 50,000,000 | 5 |
| High | Above 100,000 through 2,000,000 | 7 |
| Full | Up to 100,000 | 9 |

Both layers use the same 15% margin when changing detail. One continuous CDLOD pyramid includes all parents. Actual visible resolution varies with slope, perspective and available data. Regional terrain takes priority where installed. Local overlays can add finer detail. Full denotes the finest global base tier. It does not promise survey-grade depth or native resolution at every location. Use approved charts for navigation.

## Verifying the same files on each platform

The [reference workflow](../.github/workflows/universal-pack.yml) generates four synthetic packs once on Linux amd64 and publishes a single temporary test artifact. Each runner checks the same manifest list against the producer digest, checks every manifest and installs the verified volumes offline. The test executable has no chart compiler. It reads 127 vector meshes, tests geographic routing across four feature shards, checks terrain halo and surface classes, decodes all four basemap detail levels and checks a 90-day synthetic forecast with two current depth bins through the station index. It repeats these checks after relocation. Each reader also calculates levels, currents and subordinate events from synthetic harmonic data across a UTC year boundary. The support checks exercise file layouts and indexing. They do not run a Vulkan display or compare real-world terrain quality.

### Raspberry Pi verification

Use a native 64-bit Debian Trixie system. Extract the single `universal-reference` artifact from a successful producer job. Copy the digest printed by `sha256sum manifests.sha256` in that job. The last argument selects an existing directory on microSD or NVMe.

```sh
sudo apt install build-essential cmake libcurl4-openssl-dev libssl-dev libsqlite3-dev libzstd-dev nlohmann-json3-dev time
bash tests/pack_reference/verify-device.sh /media/usb/universal-reference "$DIGEST" /mnt/nvme
```

The script verifies all manifests, builds only the reader and records the device model, filesystem, elapsed time, peak RSS and block I/O. Timings cover the combined reference test. They cannot establish per-GiB rates on real chart collections.
