# Runtime reliability checks

The **Runtime reliability** workflow runs weekly and on demand. Add the
`runtime-reliability` label to a pull request to run it before merge. The
ordinary Trixie CI keeps its short offline unit and Vulkan fixtures.

## Local checks

With the regular build dependencies and a Clang or GCC sanitizer runtime installed,
configure separate build directories for the two CPU instrumentation modes.

```sh
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DBBN_SANITIZER=address-undefined
cmake --build build-asan --parallel 4
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
LSAN_OPTIONS="suppressions=$PWD/tests/lsan.supp" \
  ctest --test-dir build-asan --output-on-failure

cmake -S . -B build-tsan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DBBN_SANITIZER=thread
cmake --build build-tsan --parallel 4 --target scheduler-tests \
  feature-store-tests feature-inspection-tests chart-inventory-tests \
  enc-features-tests normalized-relief-tests
TSAN_OPTIONS="halt_on_error=1:second_deadlock_stack=1:suppressions=$PWD/tests/tsan.supp" \
  setarch "$(uname -m)" -R ctest --test-dir build-tsan --output-on-failure \
  -R '^(scheduler|feature-store|feature-inspection|chart-inventory|enc-features|normalized-relief)-tests$'
```

The hosted runner uses `setarch` for the instrumented process address layout.
Leak checking needs an environment in which LeakSanitizer can inspect thread
stacks. The suppression files identify Fontconfig pattern and configuration allocations
and an internal GDAL CPL lock report observed on the Ubuntu runner.

The Vulkan job uses Mesa lavapipe and the Khronos synchronization validation
layer. On a Debian system with `vulkan-validationlayers`, `mesa-vulkan-drivers`,
and `xvfb` installed, run the offline renderer fixture with the same checks.

```sh
SDL_VIDEODRIVER=x11 VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation \
VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT \
VK_DRIVER_FILES="$(find /usr/share/vulkan/icd.d -name 'lvp_icd*.json' -print -quit)" \
  xvfb-run -a -s '-screen 0 1280x800x24 -noreset' build/relief-render-tests
```

## Thread ownership

| Component | Ownership and handoff |
| --- | --- |
| SDL event loop and renderer | The UI thread drives Vulkan submission and mutates the render scene. Prepared charts and terrain arrive as immutable shared data. Presented picking keeps the referenced CPU objects alive. The renderer releases replaced GPU allocations after the last referencing submission completes. |
| Background chart loader | The loader coordinates viewport requests and preparation through the worker pool. It publishes result state to the UI mailbox under a mutex and posts a wake event after publication. |
| Relief loader | The loader owns its tile and dependency tracking. Source transfers and datum requests have dedicated workers. Mesh tasks consume captured source descriptions and publish completed immutable meshes under the loader's synchronization. |
| Raster tile cache | The cache synchronizes resident and pending tiles. Its writer thread drains pending disk work. A worker uses a leased GDAL raster dataset exclusively while decoding a window. |
| SQLite feature store | Each store serializes access to its SQLite connection and statements with the store mutex. Long-lived readers hold a generation reference while using immutable source records. |
| Scheduler and resource accounting | Pool jobs own cancellation tokens and hold admission through reservations. GPU reservations remain with the allocation through fence retirement. Release or cancellation changes available capacity before waiting jobs are notified. |
