The MIT-licensed OSEA 7 reader is copied unchanged from
[osm-chart-tiles](https://github.com/bareboat-necessities/osm-chart-tiles/tree/049f54870929dd0bc6e429b4b10a62f79a934843)
at revision 049f54870929dd0bc6e429b4b10a62f79a934843.

Update these files together:

- `include/osea/hydro.hpp`, `identity.hpp`, `reader.hpp` and `vocabulary.hpp`
- `src/reader.cpp`, `columns.hpp`, `dictionary.hpp`, `frames.hpp` and `sha256.hpp`
- `LICENSE`

Also sync `OSEA-NOTICES.md` into `docs/` for installed packages. The tests encode
their own slices with `generator/frame.cpp` and `frame.hpp`, copied to
`tests/osea`. Only the path of the `columns.hpp` include differs there.
