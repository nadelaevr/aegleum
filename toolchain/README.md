# Optional Zig toolchain for the sandbox

The project builds with any C++20 compiler. In the Rakazo sandbox there is no system
compiler, so Zig 0.17.1 can be used as a local fallback:

1. Download the Linux x86_64 Zig archive from https://ziglang.org/download/.
2. Extract it so that the executable is at `toolchain/zig/zig`.
3. Build with:

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/toolchain/zig-toolchain.cmake" \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

The Zig distribution itself is ignored by Git and is not part of the repository.
