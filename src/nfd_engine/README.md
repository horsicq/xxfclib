# Native NFD engine

The `xxfclib::nfd_engine` CMake target provides the SpecAbstract detectors through the shared C scanner. It uses compiled tables and the native format readers. Ordinary builds need neither Qt nor Python.

## Build and test

Run these commands from the xxfclib root.

```sh
cmake -S . -B build-nfd -DCMAKE_BUILD_TYPE=Release -DXXFC_BUILD_NFD_ENGINE=ON -DXXFC_BUILD_NFD_ENGINE_TESTS=ON
cmake --build build-nfd --target test_nfd_engine
ctest --test-dir build-nfd -R '^test_nfd_engine$' --output-on-failure
```

The test links the focused static archive through its public API. It covers bounded regions, cursor restoration, cancellation, archive member ownership, record order, text encodings, debug trailers, documents and bytecode. On a hosted platform with the sibling SpecAbstract checkout, the test executable can also run the generated fixture suites. The managed fixtures require a .NET SDK.

```sh
python3 ../SpecAbstract/tests/archive_detection/test_cli.py --exe build-nfd/test_nfd_engine --output build-nfd/archive.json
python3 ../SpecAbstract/tests/archive_detection/test_zip.py --exe build-nfd/test_nfd_engine --output build-nfd/zip.json
python3 ../SpecAbstract/tests/managed/test_managed.py --exe build-nfd/test_nfd_engine --output build-nfd/managed.json
```

For a structural comparison with Qt, run the following command. It checks ordered PE and .NET records, compiler and version precedence, and nested assemblies in stored and compressed ZIP members. If available, the MinGW cross-compiler also builds debug and stripped native fixtures.

```sh
python3 tests/nfd_engine/test_pe.py --exe build-nfd/test_nfd_engine --reference /path/to/nfdc
```

## Scan a file

```c
#include "xxfclib/nfd_engine/nfd_engine.h"

bool inspect_file(const char *path, xx_pd_struct *progress)
{
    xx_scan_engine engine = {0};
    xx_scan_options options;
    xx_scan_result *result;
    if (!nfd_engine_init(&engine, NULL, progress)) return false;
    xx_scan_options_init(&options);
    options.deep_scan = true;
    result = xx_scan_file(&engine, path, &options, progress);
    bool ok = result != NULL;
    if (result) {
        /* Inspect result->pRecords[0..result->nCount) here. */
        xx_scan_free_result(&engine, result);
    }
    xx_scan_options_free(&options);
    xx_scan_engine_cleanup(&engine);
    return ok;
}
```

Use `xx_scan_memory` or `xx_scan_device` for existing buffers and devices. The shared scanner owns type inference, subranges, and optional resource, overlay and archive traversal. The detector sees a bounded read-only view. Record offsets are relative to that view until the common scanner rebases them. Compressed children have decoded offsets and a separate packed range. The result owns member names and detection strings.

The PE and managed passes share one inspection. The parent records retain PE32 or PE64. CLI-specific detections share a child scan ID with the DOTNET file type and the PE scan as their parent. A managed tool requires corroborating metadata where the Qt rules require it. The ZIP-family passes emit a single container record even when all-types traversal includes multiple parents. Undetected regions receive an unknown record. Use `hide_unknown` when formatting output to suppress it.

## Refresh rules

`tools/nfd/data/nfd_tables.json` holds the source inventory and per-row provenance. Regenerate after editing the sibling SpecAbstract tables or XScanEngine labels. Review the manifest and generated C changes together.

```sh
python3 tools/nfd/generate_nfd_tables.py --import-qt
python3 tools/nfd/generate_nfd_tables.py --check --stats
```

The generator keeps Qt's enumeration order separately from the token-sorted lookup arrays. Detection logic lives in the C modules. Changes to Qt handlers also need corresponding C changes and regression tests.
