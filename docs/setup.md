# Set up BBN Chartplotter

The first interactive launch opens Setup. New profiles default to [packs-only mode](user-guide.md#first-launch-and-network-access). Four round buttons at the top show the steps: language and units, boat, charts, ready. Tap one to go straight to it. Each page has one large button that takes you onward. Every card with an arrow opens something. Swipe up and down, or use the arrows beside a list, to see more. A keyboard works too: Tab moves the focus, Enter confirms and Escape goes back.

1. **Welcome aboard.** Choose a language and tap **m**, **ft** or **fathoms** for the depth unit. Distances use nautical miles and speeds use knots. Choose **Custom** to change units individually.
2. **My boat.** Tap a measurement on the picture to enter it. Leave anything unknown blank. The trash key on the keypad clears a value. **Routes** holds the cruising speed and clearance margins. The profile stores dimensions in metres and cruising speed in knots. The routing planner can use the boat without replacing existing named routing profiles. Clearance margins alone do not account for tide, datum or survey uncertainty.
   - Tap **GPS antenna** to place the antenna. Enter the length and beam first, then drag the marker on the hull or enter the distances from the bow or stern and from the centerline. The switch beside the number selects the side. **Center** sets both offsets to zero and **Clear** removes them. The GPS fix stays at the antenna. Positive offsets in the profile point forward and to starboard from the middle of the overall length.
   - Tap **Elevation** for the vertical distance from the waterline to the antenna, and select **Above waterline** or **Below waterline**. Enter 0 for an antenna at the waterline. Clear the number if you do not know it. The profile and navigation API store `antennaElevationMeters` in metres, positive above the waterline and negative below. An absent value means unknown.
3. **Charts.** Setup opens the publisher's catalogue as a set of maps, one for each region. Tap a region, then tap a numbered chart on the map or in the list to add or remove it. **Add all charts** takes the whole region. The circled **i** shows a chart's coverage, size and date. Your choices stay when you move to another region. The magnifier searches by name.
   - **3D relief** adds the publisher's matching terrain for every chosen chart and for the required world basemap. **Tides and currents** adds the prediction data. A phone shows both switches as symbols.
   - The large button shows the size of the download. **Selected charts** beside it lists every pack once, with the space that they need and the space that is free. Tap the trash can to leave one out.
   - The gear opens storage, network mode, **Import from files** and the NOAA terms. For larger collections on a Pi, prefer SSD or NVMe storage on a mounted drive.
   - Offline, the page lists what is installed and offers **Import from files**.
   - If charts are already installed, open **Charts** from Settings and tap **Check for updates** to find newer revisions. **Update all** replaces every chart that has one. Tap a chart to update it alone. The other choices on the page stay as they are.
4. **Download.** Setup checks the storage first. If space is short, it shows the selection so that you can remove packs or choose another drive. The first download of NOAA charts asks you to accept [the NOAA terms](packs.md#noaa-agreement). Setup remembers your acceptance and asks again only when the terms change. Everything else then runs by itself. The ring combines download, unpacking and verification progress. It reaches 100% after the charts are saved and activated. Blue marks downloads, amber marks work on disk and a check mark means installed. The time left estimates downloading. Saving and any waiting packs can take more time after the last download, especially on an SD card. Tap the ring or a chart for file sizes and speed.
   - Up to four prepared volumes download at once, including parts of the same pack. A pack is unpacked and checked while it downloads if the installer is free. The world basemap installs first, followed by world 3D relief when selected. Only one revision installs at a time. Provider imports run separately.
   - After an interruption, **Retry** reuses completed revisions and partial downloads. If an optional chart fails, **Next** continues with the basemap. If an external drive is missing, reconnect it and check the storage again.
5. **All set.** Tap a card to change the boat, the antenna or the charts, or to choose a **Starting view**: the world, a position or an installed chart. Tap **Start Chartplotter**. The world basemap alone does not provide detailed nautical charts. Use current official charts and approved navigation equipment.

**Import from files** uses charts already on your device or an external drive. Open the folder where you saved the charts. Tap a chart name or **All charts in this folder**. Check the list and tap **Install**. Leave the files together so Setup can find all the parts. See [preparing files for offline use](packs.md#usb-and-offline-use) if you need to prepare a drive.

## Settings and automation

**F6** or the **Settings** tile returns to setup. Select an individual section or reopen the full wizard. Use **Ctrl+K** or **Layers → Packs** to open these same [chart installation screens](packs.md) while viewing your chart. In packs-only mode a coverage prompt can open it filtered to the viewport. Fully offline mode blocks catalogue requests and remote installs. Online mode permits the usual viewer downloads.

The standalone viewer saves a version 1 JSON profile in `$XDG_CONFIG_HOME/bbn-chartplotter/config.json` (by default `~/.config/bbn-chartplotter/config.json`) or `%APPDATA%\bbn-chartplotter\config.json` on Windows. It stores settings, unfinished selections and the accepted NOAA terms (their fingerprint and the date). Installed revisions remain in the pack registry. The profile is replaced atomically. Unknown schema versions are rejected.

- `--setup` opens the full wizard. `--skip-setup` bypasses onboarding and repair. A completed profile still applies. If the basemap or shared symbols are missing, a normal launch returns to chart installation.
- `--config FILE` selects a separate viewer profile.
- `--offline`, `--packs-only` and `--online` override the saved network setting for this run. Language, sounding units and pack directory options also take precedence.
- Pack and routing commands, preparation jobs, snapshots, fixed frame runs, overlay benchmarks and embedded hosts bypass the viewer profile. Supply paths and network flags directly for those commands.

## Embedding

Use `Storage::packs` and assign `PackRequest::onProgress` to receive per-pack installation events on the worker. Copy the event into a thread-safe queue before updating a UI. Callbacks are serialized but may originate from different workers. Downloads and extraction of different packs overlap. The fraction describes one pack. Use `activeTransfers` to count concurrent parts, and use the installed event for completion. Pass the available report’s `catalogue` to a preview and installation request to keep the same published revisions throughout review. Consult the operation for pause and terminal state and the task result for errors. Preview with `preview = true` to obtain space estimates and the NOAA agreement requirement. Set `ensurePortrayal` for installation with shared symbols or for an offline verification of the basemap and symbols.

## Choosing and downloading charts

Tap a screenshot to view it at full size. These Linux Vulkan captures use the published catalogue.

| Screen | 360 × 640 | 800 × 480 |
| --- | --- | --- |
| Regions | ![Portrait chart regions](images/setup/regions-phone.png) | ![Landscape chart regions](images/setup/regions.png) |
| Charts of a region | ![Portrait chart selection](images/setup/selection-phone.png) | ![Landscape chart selection](images/setup/selection.png) |
| Selected charts and free space | ![Portrait list of selected charts](images/setup/space-phone.png) | ![Landscape list of selected charts](images/setup/space.png) |
| Download | ![Portrait download progress](images/setup/downloads-phone.png) | ![Landscape download progress](images/setup/downloads.png) |
| NOAA terms, asked once | ![Portrait NOAA terms](images/setup/noaa-terms-phone.png) | ![Landscape NOAA terms](images/setup/noaa-terms.png) |

## Other setup screens

The picture shows where to measure the length, beam, draft and air draft. It changes with the type of boat. The GPS marker uses the length and beam that you entered.

| Screen | 360 × 640 | 800 × 480 |
| --- | --- | --- |
| Welcome aboard | ![Portrait welcome](images/setup/welcome-phone.png) | ![Landscape welcome](images/setup/welcome.png) |
| My boat | ![Portrait boat dimensions](images/setup/boat-phone.png) | ![Landscape boat dimensions](images/setup/boat.png) |
| GPS antenna | ![Portrait GPS position](images/setup/marker-phone.png) | ![Landscape GPS position](images/setup/marker.png) |
| Antenna elevation | ![Portrait antenna elevation](images/setup/waterline-phone.png) | ![Landscape antenna elevation](images/setup/waterline.png) |
| All set | ![Portrait last page](images/setup/review-phone.png) | ![Landscape last page](images/setup/review.png) |

![Storage folder, network mode and import from files](images/setup/storage.png)
