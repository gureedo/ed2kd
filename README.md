# ed2kd

eDonkey2000 server.

### Build instructions

Requirements:
- C23 compiler, e.g. GCC 16, Clang 23 or Visual Studio 2026
- [CMake](https://cmake.org/) >= 3.21
- [Conan](https://conan.io/) >= 2 (`pip install conan`)

All libraries (libevent, zlib, sqlite, inih, parg, uthash, gtest for unit tests) are fetched or built by Conan.

A release build combines three profiles from the `conan/profiles` directory, in this order:

| Platform | Common | Compiler | Release |
|---|---|---|---|
| Windows, Visual Studio 2026 | `common` | `msvc195` | `msvc-release` |
| Linux, GCC 16 | `common` | `linux-gcc16` | `linux-release` |
| Linux, Clang 23 | `common` | `linux-clang23` | `linux-release` |

```shell
# Windows
conan build . -pr:a conan/profiles/common -pr:a conan/profiles/msvc195 -pr:a conan/profiles/msvc-release -l conan/windows.lock -b missing
# Linux
conan build . -pr:a conan/profiles/common -pr:a conan/profiles/linux-gcc16 -pr:a conan/profiles/linux-release -l conan/linux.lock -b missing
```

For a debug build replace the release profile with `-s:a build_type=Debug`:

```shell
conan build . -pr:a conan/profiles/common -pr:a conan/profiles/msvc195 -s:a build_type=Debug -l conan/windows.lock -b missing
```

All builds have debug symbols.

`conan/windows.lock` and `conan/linux.lock` pin the exact library revisions, use the one for your platform.
After changing requirements in `conanfile.py` (or to pick up new recipe revisions) regenerate both:

```shell
conan lock create . -pr:a conan/profiles/common -pr:a conan/profiles/msvc195 -pr:a conan/profiles/msvc-release --lockfile="" --lockfile-out=conan/windows.lock --update
conan lock create . -pr:a conan/profiles/common -pr:a conan/profiles/linux-gcc16 -pr:a conan/profiles/linux-release --lockfile="" --lockfile-out=conan/linux.lock --update
```

Release profiles also harden the executables and the libraries linked into them: stack cookies, Control Flow Guard,
ASLR, DEP and CET with Visual Studio; `_FORTIFY_SOURCE`, stack protection, zeroed locals, CET/BTI and full RELRO on Linux.
Libraries built with other flags are not reused, so changing the flags rebuilds
the libraries.

Other compilers can use a profile detected by Conan together with `common`, if their C library has
`<threads.h>` (macOS does not):

```shell
conan profile detect
conan build . -pr:a default -pr:a conan/profiles/common -b missing
```

Executables are placed in `build/src/Release` (`ed2kd`) and `build/eb/Release` (`eb`) with Visual Studio,
`build/Release/src` and `build/Release/eb` with other compilers.

The version is set in `conanfile.py` and can be overridden with `--version`, e.g. `--version 17.16`.

### Unit tests

Tests are in the `tests` directory, `conan build` builds and runs them. Turn them off with
`-c tools.build:skip_test=True`. To run them again after a build:

```shell
ctest --preset conan-release --output-on-failure
```

### Redistributable binaries

By default GCC and Clang builds are optimized for the build machine. For redistributable binaries
use CMake option `-DED2KD_NATIVE_ARCH=OFF`:

```shell
conan install . -pr:a conan/profiles/common -pr:a conan/profiles/msvc195 -pr:a conan/profiles/msvc-release -l conan/windows.lock -b missing
cmake --preset conan-release -DED2KD_NATIVE_ARCH=OFF   # conan-default with Visual Studio
cmake --build --preset conan-release
```

### Configuration

Copy `ed2kd.conf.dist` to `ed2kd.conf` in the working directory and edit it. The file uses INI syntax.
