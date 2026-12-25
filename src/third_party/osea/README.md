The MIT-licensed OSEA 7 reader is copied unchanged from
[osm-chart-tiles](https://github.com/bareboat-necessities/osm-chart-tiles/tree/548b3aec59865432a05d63e7baf1a1326d90761e)
at revision 548b3aec59865432a05d63e7baf1a1326d90761e.

Update these files together:

- `include/osea/hydro.hpp`, `identity.hpp`, `reader.hpp` and `vocabulary.hpp`
- `src/reader.cpp`, `columns.hpp`, `dictionary.hpp`, `frames.hpp` and `sha256.hpp`
- `LICENSE`

Also sync `OSEA-NOTICES.md` into `docs/` for installed packages. The tests encode
their own slices with `generator/frame.cpp` and `frame.hpp`, copied to
`tests/osea`. Only the path of the `columns.hpp` include differs there.
