# Gateway UI P0

This directory contains the Qt frontend scaffold introduced in P0.

## Supported environment

- Qt: `6.10.1 mingw_64`
- Compiler: `mingw1310_64`
- Build system: `qmake + mingw32-make`

## Open in Qt Creator

Open `ui/gateway-ui.pro` in Qt Creator and select the `Qt 6.10.1 mingw_64` kit.

Shadow build is recommended so generated files stay outside the source tree.

## Command-line build

Run the build from a separate directory:

```powershell
mkdir build-ui
cd build-ui
qmake ..\ui\gateway-ui.pro
mingw32-make
```

The frontend executable name is `gateway-ui.exe`.

## Output layout

- Frontend outputs must not be written to the repo root `bin/`.
- P0 keeps frontend outputs inside the qmake build tree.
- Release packaging still follows the split layout: `release/ui/` and `release/backend/`.
