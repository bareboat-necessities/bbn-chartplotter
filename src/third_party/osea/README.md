The MIT-licensed OSEA 7 reader is copied unchanged from
[osm-chart-tiles](https://github.com/bareboat-necessities/osm-chart-tiles/tree/0587f4640914e6a1e226f20769d0bd92aa9ca31a)
at revision 0587f4640914e6a1e226f20769d0bd92aa9ca31a.

Update these files together:

- `include/osea/hydro.hpp`, `identity.hpp`, `reader.hpp` and `vocabulary.hpp`
- `src/reader.cpp`, `columns.hpp`, `dictionary.hpp`, `frames.hpp` and `sha256.hpp`
- `LICENSE`

Also sync `OSEA-NOTICES.md` into `docs/` for installed packages. The tests encode
their own slices with `generator/frame.cpp` and `frame.hpp`, copied to
`tests/osea`. Only the path of the `columns.hpp` include differs there.
