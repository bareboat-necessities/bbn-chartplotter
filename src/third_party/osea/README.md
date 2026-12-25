The MIT-licensed OSEA 7 reader is copied unchanged from
[osm-chart-tiles](https://github.com/bareboat-necessities/osm-chart-tiles/tree/726ab5faac123e9cf27d548482760aa8e8c2d1d9)
at revision 726ab5faac123e9cf27d548482760aa8e8c2d1d9.

Update these files together:

- `include/osea/hydro.hpp`, `identity.hpp`, `reader.hpp` and `vocabulary.hpp`
- `src/reader.cpp`, `columns.hpp`, `dictionary.hpp`, `frames.hpp` and `sha256.hpp`
- `LICENSE`

Also sync `OSEA-NOTICES.md` into `docs/` for installed packages. The tests encode
their own slices with `generator/frame.cpp` and `frame.hpp`, copied to
`tests/osea`. Only the path of the `columns.hpp` include differs there.
