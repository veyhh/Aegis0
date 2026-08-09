# Build & Deploy

## One-time setup

`driver/AegisDriver.cpp` has no `.vcxproj` in this repo — WDK project files are
tied to the exact local Visual Studio + WDK install, so they aren't generated
here. Do this once:

1. In Visual Studio, create a **"Kernel Mode Driver, Empty (KMDF)"** project
   named `AegisDriver` (any location — the default `x64/Debug` output layout
   is what `deploy.bat` expects).
2. Add the existing `driver/AegisDriver.cpp` and `shared/aegis_shared.h` to
   the project (Add Existing Item, don't copy).
3. Build once (Debug|x64) to confirm the WDK toolchain resolves — this
   produces `driver/x64/Debug/AegisDriver.sys`.

From then on, `deploy.bat` handles everything: it rebuilds the Rust client,
tears down any previously loaded `Aegis0` service, re-registers and starts
the driver, and runs the client against a test PID. Re-run the Visual Studio
build only when `AegisDriver.cpp` changes.

## Running `deploy.bat`

Requires an elevated (Administrator) terminal — the script checks and exits
if it isn't. Requires `bcdedit /set testsigning on` (+ reboot) for the
driver to load, since it isn't production-signed.

Loading a kernel driver is Ring 0 code execution: a bug here can BSOD the
machine. Prefer a VM for iteration.
