# Set up BBN Chartplotter

The first interactive launch opens Setup. New profiles default to [packs-only mode](user-guide.md#first-launch-and-network-access). The six steps at the top show your progress. Use the left and right arrows to see more choices on small screens. Use Tab and Enter or tap a field to edit it. **Clear** removes an entry.

1. Choose a language and units. Maritime metric uses metres, nautical miles and knots. Choose **Custom** to change units individually. **Network** explains the offline, packs-only and online modes. **Skip to charts** goes straight to chart sources. Use **Back** to return.
2. Enter known dimensions. Leave anything unknown blank. Open **Routing settings** for cruising speed and clearance margins. The profile stores dimensions in metres and cruising speed in knots. The routing planner can use the boat without replacing existing named routing profiles. Clearance margins alone do not account for tide, datum or survey uncertainty.
3. Enter the antenna distances or drag on the hull after entering length and beam. Midship is halfway along the overall length. Positive offsets point forward and to starboard. Choose **Position unknown** to clear the horizontal offsets or **Reset to center** to set them to zero. The GPS fix stays at the antenna.
   - Tap **Antenna elevation** to record the vertical distance from the waterline to the GPS antenna. Select **Above waterline** or **Below waterline** and enter the distance in metres or feet, using the selected boat units.
   - Select **At waterline** for zero or **Unknown elevation** to leave it unspecified. Horizontal changes preserve elevation. The profile and navigation API store `antennaElevationMeters` in metres, positive above the waterline and negative below. An absent value means unknown. The review screen shows elevation separately from air draft.
4. On **Charts and storage**, choose a writable folder on a mounted drive or keep the default packs folder. For larger collections on a Pi, prefer SSD or NVMe. **Browse catalogue** contacts the publisher. Choose a region, search by name or tap the map. Tap a chart row to add or remove it. Tap the circled **i** to see its coverage. The number beside **Your cart** counts each selected pack once, including the world basemap and automatic relief. The cart keeps your choices across regions. **Include 3D relief** follows the publisher’s links for selected charts and the required world basemap. The cart lists each pack separately and counts shared relief once. Turn it off to keep only manually chosen relief. Open **Review cart** to remove optional items, then **Review** to confirm the list and any required agreement. Setup checks storage automatically. If space is short, remove packs or choose another drive.
5. Tap **Install**. Up to four prepared volumes download at once, including parts of the same pack. The ring combines download, unpacking and verification progress. It reaches 100% after the charts are saved and activated. The installed count advances when each chart is ready to use. Blue marks downloads, amber marks work on disk, and a green check means installed. The time left estimates downloading. A pack is unpacked and checked while it downloads if the installer is free. Saving and any other waiting packs can take more time after the last download, especially on an SD card. The world basemap installs first, followed by world 3D relief when selected. Other downloads can continue in the meantime. Only one revision installs at a time. Provider imports run separately. Waiting charts start automatically. Tap **Details** for file sizes. To change a previous setting, tap its step at the top. During installation, choose whether to keep installing or stop and go back. After an interruption, check the selection again to reuse completed revisions and partial downloads. If an optional pack fails, verify the basemap to continue. If an external drive is missing, reconnect it before checking storage again.
6. Review installed coverage and boat settings. Tap **Starting view** to choose the world overview, home port coordinates or an installed region. Tap **Start Chartplotter**. The world basemap alone does not provide detailed nautical charts. Use current official charts and approved navigation equipment.

For file sizes, free space or transfer speed, press and hold **Your cart** or the download summary. You can also right-click, press **I**, or choose **Details** at review. Tap **Back** to return.

Choose **Import from files** to use charts already on your device or an external drive. Open the folder where you saved the charts. Tap a chart name or **All charts in this folder**. Review the list and tap **Install**. Leave the files together so Setup can find all the parts. See [preparing files for offline use](packs.md#usb-and-offline-use) if you need to prepare a drive.

## Settings and automation

**F6** or the **Settings** tile returns to setup. Select an individual section or reopen the full wizard. Use **Ctrl+K** or **Layers → Packs** to open these same [chart installation screens](packs.md) while viewing your chart. In packs-only mode a coverage prompt can open it filtered to the viewport. Fully offline mode blocks catalogue requests and remote installs. Online mode permits the usual viewer downloads.

The standalone viewer saves a version 1 JSON profile in `$XDG_CONFIG_HOME/bbn-chartplotter/config.json` (by default `~/.config/bbn-chartplotter/config.json`) or `%APPDATA%\bbn-chartplotter\config.json` on Windows. It stores settings and unfinished selections. Installed revisions remain in the pack registry. The profile is replaced atomically. Unknown schema versions are rejected.

- `--setup` opens the full wizard. `--skip-setup` bypasses onboarding and repair. A completed profile still applies. If the basemap or shared symbols are missing, a normal launch returns to chart installation.
- `--config FILE` selects a separate viewer profile.
- `--offline`, `--packs-only` and `--online` override the saved network setting for this run. Language, sounding units and pack directory options also take precedence.
- Pack and routing commands, preparation jobs, snapshots, fixed frame runs, overlay demos and embedded hosts bypass the viewer profile. Supply paths and network flags directly for those commands.

## Embedding

Use `Storage::packs` and assign `PackRequest::onProgress` to receive per-pack installation events on the worker. Copy the event into a thread-safe queue before updating a UI. Callbacks are serialized but may originate from different workers. Downloads and extraction of different packs overlap. The fraction describes one pack. Use `activeTransfers` to count concurrent parts, and use the installed event for completion. Pass the available report’s `catalogue` to a preview and installation request to keep the same published revisions throughout review. Consult the operation for pause and terminal state and the task result for errors. Preview with `preview = true` to obtain space estimates and the NOAA agreement requirement. Set `ensurePortrayal` for installation with shared symbols or for an offline verification of the basemap and symbols.

## Choosing and downloading packs

The portrait layout puts the cart above the list. On wider displays the cart stays beside it. Tap a screenshot to view it at full size. These Linux Vulkan captures use the published catalogue for selection and installation review. The queue shows sample transfer events.

| Screen | 360 × 640 | 800 × 480 |
| --- | --- | --- |
| Chart selection | ![Portrait chart selection](images/setup/selection-phone.png) | ![Landscape chart selection](images/setup/selection.png) |
| Installation review | ![Portrait installation review](images/setup/space-phone.png) | ![Landscape installation review](images/setup/space.png) |
| Four downloads | ![Portrait download queue](images/setup/downloads-phone.png) | ![Landscape download queue](images/setup/downloads.png) |

## Other setup screens

The boat diagram shows where to measure draft and air draft. On a phone the diagram sits above the fields. The GPS marker uses the length and beam you entered.

| Screen | 360 × 640 | 800 × 480 |
| --- | --- | --- |
| Welcome | ![Portrait welcome](images/setup/welcome-phone.png) | ![Landscape welcome](images/setup/welcome.png) |
| My boat | ![Portrait boat dimensions](images/setup/boat-phone.png) | ![Landscape boat dimensions](images/setup/boat.png) |
| GPS antenna | ![Portrait GPS position](images/setup/marker-phone.png) | ![Landscape GPS position](images/setup/marker.png) |

![Antenna elevation options relative to the waterline](images/setup/waterline.png)

![Chart sources and storage](images/setup/storage.png)

![Unpacking the world basemap alongside downloads](images/setup/installation.png)

![Final review with a world basemap and no detailed nautical charts](images/setup/review.png)
