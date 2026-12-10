# Spatial ENC metadata

Spatial metadata is read from the generation-pinned normalized feature store. The resolver takes a geographic working window and the immutable dataset version. It uses SQLite R-tree candidates and exact geometry predicates, then reuses the worker-owned working set for point lookups and batched observations. Geometry partitioning reports the applicable observations for each piece of a line or polygon and complements the inventory's existing exact chart coverage. A caller must retain the dataset generation while reading its records and rebuilding the working set. Results preserve the raw attribute value along with the field name, resolution method, and source record identity when available.

## How measurements get their references

| Measurement | S-57 ENC | S-101 ENC |
| --- | --- | --- |
| Depth attributes and depth contours | `M_SDAT.VERDAT` inside a regional area and `DSPM.SDAT` elsewhere. The ENC Use of the Object Catalogue prohibits `VERDAT` on individual depth objects. | The covering `SoundingDatum.verticalDatum` supplies the reference for depth attributes such as `valueOfSounding` and `valueOfDepthContour`. |
| Sounding coordinate Z | The same regional and dataset sounding references as other encoded depths. | The Z coordinate has its own vertical CRS in the dataset, referenced by `VCID`. The normalized record exposes it as `sourceVerticalCrs` when the driver supplies it. A missing CRS leaves the sounding's reference unknown. |
| Elevation | The applicable `M_VDAT.VERDAT` or dataset `DSPM.VDAT`, with a supported feature-level vertical datum for the measurements it qualifies. | `VerticalDatumOfData.verticalDatum` supplies the geographic reference. Individual elevation measurements can have a separately encoded vertical datum where the feature definition permits it. |
| Overhead vertical clearance | An explicit `VERDAT` on the clearance feature applies to the eligible clearance attributes. The vertical datum for heights applies where the clearance and height datum coincide. | The scope is the actual clearance feature, such as a bridge span. Edition 2.1.0 carries the override in `datumDifferenceInformation.verticalDatum`. Older records can expose the direct `verticalDatum` attribute. |
| Horizontal coordinates | WGS 84, identified by `DSPM.HDAT` value 2. `M_HOPA` can carry information about the original geodetic datum and shift. | The persistent geographic coordinates use WGS 84. A sounding's vertical CRS is an additional reference for Z. |
| Units | `DSPM.DUNI`, `HUNI` and `PUNI` are metres in an ENC. The depth and height units are distinct fields, and the clearance uses the height unit. | The depth, height and positional-uncertainty units are metres. |

The definitions above follow the [S-57 Use of the Object Catalogue for ENC, Edition 4.4.0, §§2.1.1–2.1.5](https://iho.int/uploads/user/pubs/standards/s-57/S-57%20Appendix%20B.1%20Annex%20A_Ed%204.4.0_FINAL.pdf), the [S-57 ENC Product Specification, §6.3.2.3](https://iho.int/uploads/user/pubs/standards/s-57/20ApB1.pdf), and the [S-101 Data Classification and Encoding Guide, Edition 2.1.0, §§2.5.4, 3.9.1 and 3.10.1](https://registry.iho.int/cmm/downLoad.do?idx=1144).

An observation on an area boundary can apply to multiple regions. A point or a line lying along a shared boundary retains all incident area records. A line or polygon that only touches at a single point does not create a lower-dimensional portion. Polygon holes remain exclusions, and antimeridian positions use equivalent longitude copies for spatial predicates. Where geographic metadata areas disagree, the result preserves the competing values and reports ambiguity. The value of a regional field and the underlying source geometry are separate. This permits relief to process the exact portions without assigning the region of the line's first vertex to its full length.

## Quality and provenance

| Topic | Interpretation |
| --- | --- |
| Geographic bathymetric quality | S-57 `M_QUAL.CATZOC` is the zone of confidence. When `DRVAL2` is encoded, the quality applies only at that depth or shallower. `DRVAL1` describes a sweep when encoded. `SOUACC` then qualifies the swept depth. Native S-101 `QualityOfBathymetricData` can provide quality for specific depth bands and can have separate assessment, seafloor coverage and uncertainty attributes. |
| Survey and individual measurements | S-57 `M_SREL` and S-101 `QualityOfSurvey` describe the survey. S-57 `QUASOU` on a feature expresses the sounding quality that differs from `M_SREL`. Feature `SOUACC` and `TECSOU` can differ from `M_QUAL`. The normalized model also retains the S-101 spatial quality of applicable measurements where the corresponding association is present. |
| Non-bathymetric data | S-57 `M_ACCY` covers the positions of non-bathymetric data. Its equivalent is `QualityOfNonBathymetricData`. The quality on a metadata object's spatial primitive qualifies the geometry of that metadata object itself. |
| Source and dates | `SURATH` records survey authority on `M_SREL`. S-57 `SORIND` and `SORDAT` can identify the source on an individual object. Survey dates, the source date, and the fixed or periodic validity of a feature have different meanings. The old S-57 Survey Source object was `M_SSOR`, which the catalogue marks deleted and superseded by `M_SREL`. |
| Coverage | S-57 `M_COVR.CATCOV` and S-101 `DataCoverage` describe the dataset footprint. A no-coverage polygon excludes the overlapping footprint where both are encoded. An area can have chart coverage and still have incomplete or unassessed bathymetry. Unsurveyed areas and seafloor completeness therefore remain independent of the chart footprint. |

These rules follow the [S-57 Use of the Object Catalogue, §§2.2.3–2.2.5 and §2.8](https://iho.int/uploads/user/pubs/standards/s-57/S-57%20Appendix%20B.1%20Annex%20A_Ed%204.4.0_FINAL.pdf), the [S-57 Object Catalogue, Chapter 1](https://iho.int/uploads/user/pubs/standards/s-57/31ApAch1.pdf#page=233), and the [S-101 Data Classification and Encoding Guide, §§2.5.3, 3.4–3.5, 3.8, 3.11 and 24.5](https://registry.iho.int/cmm/downLoad.do?idx=1144). The [S-65 Annex B conversion guidance, Edition 2.1.0, §§2.1 and 2.2](https://iho.int/uploads/user/pubs/standards/s-65/S-65%20Annex%20B_Ed%202.1.0_FINAL.pdf) describes the mappings between these source models.

## Scope and limitations

- Resolution operates on metadata that ingestion preserved. Older drivers and catalogues can omit S-101 attribute occurrences, spatial associations, and named vertical references. The mandatory tests use normalized S-101 fixtures and do not require a native S-101 driver. [GDAL S-101 driver documentation](https://gdal.org/en/latest/drivers/vector/s101.html)
- Dates and quality categories are retained as encoded observations where supported by the normalized model. A general point query without an observation depth can report a depth-restricted quality layer as conditional. The engine does not derive a point uncertainty or interpolated terrain confidence from a zone-of-confidence category.
- A metadata datum identifies a source measurement's reference. Converting original observations into a common physical reference requires an applicable datum-transformation model. S-101 datum-separation metadata can describe a location or station and should be retained with its scope. Its presence alone does not supply a model over a terrain tile.
- A metadata window admits up to 4,096 regions and 24 MiB of estimated resident record storage. GEOS topology and partition working memory are also budgeted. The resolver reports an incomplete working set if it cannot admit all applicable records. Each working set belongs to the worker that built it and is discarded with that query or terrain partition.

## Offline measurements

`ctest --test-dir build -R '^spatial-metadata-tests$' --output-on-failure` exercises the mandatory small fixtures. They cover conflicting datums, polygon holes, boundary points, antimeridian samples, native sounding references, immutable generations and a narrow datum region crossed by a line with no intermediate vertices.

`build/spatial-metadata-tests --benchmark` creates a synthetic region grid and reports working-set load, batched point throughput, exact line partition throughput, peak managed memory and peak process RSS. The benchmark runs separately from CTest and requires no chart downloads or datum service.
