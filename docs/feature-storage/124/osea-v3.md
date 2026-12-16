# Six-band OSEA 3 verification

The candidate uses the [standalone reader and vocabulary](https://github.com/bareboat-necessities/osm-chart-tiles/tree/e7219abac3db4f69a0ab2d4588b18cb91f515158). The BBN comparison build was 387bedd99990da3a110d38227526506155851745 with its pinned OSEA 2 reader. The generator comparison used identical frozen inputs [documented here](https://github.com/bareboat-necessities/osm-chart-tiles/blob/f338447baa20a0a243db5f2453ab6123e6ae994c/docs/v3-measurements.md).

Build the offline checker with `cmake --build build --target osea-product-check`. Place the candidate catalog beside its named packs. Run both checks, with the first executable built in the upstream project.

~~~sh
osea-inspect /path/to/catalog.json --verify
build/osea-product-check /path/to/catalog.json > candidate.tsv
~~~

The BBN check validates the catalog through the provider, verifies each pack once, hashes and extracts each slice, and streams each chart through the adapter. Output follows catalog order. Columns are chart identity, record count and a SHA-256 digest over ordered model fields, identifiers, type, links, scales, bounds and WKB. The same checker source linked against the comparison BBN libraries permits an independent baseline without a second decoder in the product.

## Local evidence on Debian Trixie amd64

- All 311 charts from the six-band fixture produced identical BBN reports. Report SHA-256 was `7a91d58c1e9f0cb3b442b43afd1cbcc99c3db9dd60e49b0849791e9b679dc594`.
- All 21 matched site tiles produced identical BBN reports. Report SHA-256 was `00403e4d65651c79fb97cc76a2bc2abfd30b2256d83604a695f2affcc8ecb064`.
- Cold preparation, warm reopen and safety contour changes used one and eight workers. Both builds retained the same 99,538 ordered database records including payloads, geometry and owner ordinals, and the same 42 prepared mesh hashes per worker count. The 21 generation manifests changed because tile digests, normalization and paths changed.
- Tests cover rejection of old catalogs, old headers and a working frame beneath a v3 header. A stale installed revision was hidden from search and offline candidates, allowed a new activation, and could not become a rollback target. A separate provider remained visible.

## Matched offline preparation

Three alternating pairs per worker count on the same machine used the 21 pinned tiles, one tile per local pack. These medians compare 387bedd99990da3a110d38227526506155851745 with c30d8e1a163005851df4c4adc61b8813fc5c1c70, before the cache enum follow-up.

| Workers | Version | Cold seconds | Warm seconds | Changed safety seconds | Cold peak RSS, KiB |
|---:|---:|---:|---:|---:|---:|
| 1 | 2 | 13.3160 | 0.2473 | 5.6001 | 103,064 |
| 1 | 3 | 13.6152 | 0.2117 | 5.7685 | 102,844 |
| 8 | 2 | 6.1259 | 0.1920 | 2.2721 | 127,808 |
| 8 | 3 | 6.2261 | 0.2333 | 1.9587 | 125,572 |

All twelve preparations yielded the same ordered record digest `833319929075e35a968bc990818b963fe69e3c0499647a785f901ef6c16137bc` and the same 42 prepared meshes. The faster standalone decode did not translate to an overall preparation speedup. Both cold medians rose slightly. Warm and changed-safety results varied by worker count.

## Shared catalog and feature types

The pinned reader supplies the producer, product, feature class and association enums. BBN uses the upstream source and attribute dictionary for known keys at the adapter boundary. No numeric wire code is assumed to mean the same thing as a BBN database ID. Product, class and link spellings remain available to inspection. The active product name comes from the upstream identity header.

## Production gate

The two samples leave European release coverage unverified. Compare the complete six-band candidate with a frozen baseline from the same source snapshot, including shared edges and ordered records. Verify the regional packs and the stable catalog after publication. Keep the BBN switch in draft until then. The new provider requires fresh downloads. No Raspberry Pi or physical SD measurements are included.

### Full European comparison

The read-only [comparison workflow](../../../.github/workflows/osea-europe.yml) freezes the completed 519-region production snapshot. The immutable working index is `a0bbe3ceb7ab3b411f519faaf50dfd0a646542b17cd6ad947f5bd5f18150c21f`. Its matching v2 catalog is `cf18e8c154f84faee0e2d0a6d0ae95754a9cc278b54e0e8be23b0181549e323d` with 32,887 charts across six bands. Each job verifies its own input by hash. The baseline job uses the previous reader in a separate checkout. The candidate job rebuilds from the working packs, verifies the vendored source against the pinned upstream commit, and measures the elapsed production time. The comparison requires identical ordered dumps, coverage and BBN reports. Only the small reports are uploaded. This workflow has no release permissions.
