# Lerp Image Viewer

Pure C++23 Image Viewer (`lerp-view`) with smooth zoom/pan, rotation/flip, metadata inspector, and directory navigation.

## Dependencies
- [LerpKit](https://github.com/thelerp/lerpkit) (`find_package(LerpKit 1.0 REQUIRED)`)
- Extra dependencies: None (pure C++23 + LerpKit)

## Build & Install

```bash
cmake -S . -B build -G Ninja \
  -DCMAKE_INSTALL_PREFIX="$HOME/.local" \
  -DCMAKE_PREFIX_PATH="$HOME/.local"
cmake --build build -j"$(nproc)"
cmake --install build --prefix "$HOME/.local"
```
