# Paired scale portrayal measurements

Platform `x86_64`.

Each renderer measurement includes the complete offscreen-to-present path. Missing counters appear as `—`.
Preparation is offline, and cold runs start without prepared ENC meshes. The OS page cache is shared.

| View | Frames requested | Baseline CPU p50 / p95 / p99 ms | Candidate CPU p50 / p95 / p99 ms | Candidate annotations rendered |
| --- | ---: | ---: | ---: | ---: |
| gulf-4610-mpp | 120 | 209.037 / 371.608 / 415.490 | 172.186 / 260.103 / 273.480 | 474 |
| new-york-4610-mpp | 120 | 227.522 / 435.378 / 595.156 | 176.541 / 324.586 / 499.884 | 227 |
| new-york-10-mpp | 120 | 90.232 / 205.599 / 396.006 | 85.721 / 153.569 / 236.410 | 402 |
| boston-2-mpp | 120 | 33.028 / 39.155 / 226.731 | 33.454 / 49.577 / 153.317 | 72 |
| boston-2-mpp repeat | 150 | 39.297 / 65.506 / 104.819 | 35.696 / 68.410 / 181.487 | 72 |
