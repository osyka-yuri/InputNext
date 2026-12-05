# Third-party notices

## Catch2

- Version: 3.16.1
- Source: https://github.com/catchorg/Catch2/tree/v3.16.1
- License: Boost Software License 1.0
- Use: build-time test dependency; not linked into runtime components.

The upstream archive contains the complete license in `LICENSE.txt`. The archive URL and SHA-256 are pinned in `tests/CMakeLists.txt`.

## toml++

- Version: 3.5.1
- Source: https://github.com/marzer/tomlplusplus/tree/v3.5.1
- License: [MIT License](licenses/third-party/MIT-tomlplusplus.txt)
- Use: statically compiled TOML 1.0 parser for per-game profiles.

The archive URL and SHA-256 are pinned in `cmake/Toml.cmake`.
`cmake/LimitTomlTables.cmake` applies a source-verified table-count limit to protect profile parsing from deeply nested dotted keys.

## Microsoft GameInput

- Version: 4.1.315
- Source: https://www.nuget.org/packages/Microsoft.GameInput/4.1.315
- Use: native API headers and the architecture-matched app-local runtime and Raw Input proxy.

The headers use the [MIT License](licenses/third-party/MIT-GameInput.txt). The runtime binaries retain the [Microsoft license terms](licenses/third-party/Microsoft-GameInput.txt) and [third-party notices](licenses/third-party/NOTICE-GameInput.txt) supplied with the package. The package URL and SHA-256 are pinned in `cmake/GameInput.cmake`.

## Rust for Windows

- Packages: `windows-sys` 0.101.0 and `windows-link` 0.101.0
- Source: https://github.com/microsoft/windows-rs
- License: [MIT License](licenses/third-party/MIT-windows-rs.txt)
- Use: Windows API bindings and imports in the system input companion.

