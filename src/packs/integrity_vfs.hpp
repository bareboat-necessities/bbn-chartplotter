// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

namespace chart_api::packs {

// A SQLite VFS for integrity checks. A check visits each B-tree from its last
// page to its first. Kernel readahead follows forward reads only, so every page
// outside the page cache costs a separate random read, at a few MB/s on a
// microSD card. This VFS requests the preceding 2 MiB instead. Everything
// else is the default VFS. Returns null, the default, where hints have no effect.
const char* integrityVfs();

} // namespace chart_api::packs
