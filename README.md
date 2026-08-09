<div align="center">

# Aegis0

**A multi-layered anti-cheat prototype: a Ring 0 handle-integrity driver, a Rust user-mode broker, and a behavioral scoring pipeline — fused into a single enforcement decision.**

![C++](https://img.shields.io/badge/C++-WDK-00599C?logo=cplusplus&logoColor=white)
![Rust](https://img.shields.io/badge/Rust-2024-000000?logo=rust&logoColor=white)
![Python](https://img.shields.io/badge/Python-asyncio-3776AB?logo=python&logoColor=white)
![Windows](https://img.shields.io/badge/Windows-x64-0078D4?logo=windows&logoColor=white)
![Status](https://img.shields.io/badge/status-prototype-orange)

</div>

---

> [!WARNING]
> **This is a research prototype, not a shipping anti-cheat.** The kernel driver is real and functional, but the Ring 3 pipeline is scaffolding: mouse capture returns a synthetic sample, the "ML" model is a placeholder heuristic, the telemetry backend accepts bytes and discards them, and enforcement logs instead of terminating. Loading the driver requires test-signing mode and executes unsigned Ring 0 code — **use a VM**.

## The idea

Most cheat detection fails in one of two directions. Purely behavioral detection (*"that aim is too smooth to be human"*) produces false positives — mouse smoothing, high-DPI hardware, and unusual play styles all look synthetic. Purely memory-based detection produces false negatives — a cheat that reads game memory through a handle someone else already opened never trips a create-time check.

Aegis0's premise is that neither signal should act alone:

- **Ring 0** observes *what was attempted* against the protected process — handle opens and duplications, at the kernel object layer, before the handle ever reaches the requester.
- **Ring 3** observes *how the player moves* — mouse kinematics scored for inhuman smoothness.

Each is circumstantial by itself. A debugger or an overlay produces kernel alerts. Mouse smoothing produces high ML confidence. Only the **conjunction** — a high-confidence aimbot signature *and* a live kernel-observed handle-duplication attempt in the same window — crosses the bar for enforcement.

```
ml_confidence > 0.90  AND  kernel_alerts > 0   →  TerminateGame
anything else                                  →  Monitor
```

That conjunction is the whole design, and it lives in [`client/src/decision.rs`](client/src/decision.rs).

## Architecture

```mermaid
flowchart TB
    subgraph R0["Ring 0 — driver/AegisDriver.cpp"]
        OB["ObRegisterCallbacks<br/>PsProcessType, altitude 320000"]
        STRIP["Strip PROCESS_VM_READ<br/>PROCESS_VM_WRITE"]
        RING["Alert ring buffer<br/>32 entries, spinlock"]
        DECOY["Decoy entity<br/>NonPagedPoolNx honeypot"]
        OB --> STRIP
        OB --> RING
    end

    subgraph R3["Ring 3 — client/ (Rust)"]
        CAP["telemetry.rs<br/>raw mouse samples"]
        FEAT["features.rs<br/>velocity → accel → jerk"]
        ML["ml_runtime.rs<br/>behavioral score 0.0–1.0"]
        DEC["decision.rs<br/>risk fusion"]
        CAP --> FEAT --> ML --> DEC
    end

    subgraph BE["Ring 3 — backend/ (Python)"]
        SRV["asyncio ingest<br/>127.0.0.1:8080"]
    end

    RING -- "IOCTL_AEGIS_GET_ALERTS" --> DEC
    DEC -- "IOCTL_AEGIS_SET_PID" --> OB
    DEC -.-> SRV
```

### Ring 0 — handle integrity

The driver registers an `ObRegisterCallbacks` pre-operation callback on `PsProcessType` for both `OB_OPERATION_HANDLE_CREATE` and `OB_OPERATION_HANDLE_DUPLICATE`. When a handle is requested against the latched protected PID, it masks `PROCESS_VM_READ` and `PROCESS_VM_WRITE` out of `DesiredAccess` — the caller still gets a handle, just not one that can read or write the game's memory.

The **duplicate** path is the interesting one. It lets a process inherit access through a handle another process already opened, sidestepping the create-time check entirely. So duplication is handled as *strip-and-log*, not silent-drop: the driver records the PID that would have received the handle into a fixed-size ring buffer, and the Rust client drains it as corroborating evidence.

The callback runs on arbitrary threads up to `DISPATCH_LEVEL`, on the hot path of every process-handle operation system-wide. It never blocks and never allocates — the alert log is a preallocated array behind a `KSPIN_LOCK`.

There is also a **decoy**: a `FakeEntityList` of plausible-looking health/position floats allocated from `NonPagedPoolNx`. Cheats that pattern-scan for game state find it first. Access detection on top of it (guard pages / PTE monitoring) is not wired up yet.

### IOCTL protocol

Defined once in [`shared/aegis_shared.h`](shared/aegis_shared.h) and mirrored on the Rust side with `#[repr(C)]`. All `METHOD_BUFFERED`, custom device type `0x8000`.

| IOCTL | Code | Direction | Payload |
|---|---|---|---|
| `IOCTL_AEGIS_PING` | `0x800` | — | liveness check |
| `IOCTL_AEGIS_SET_PID` | `0x801` | in | `AegisTargetConfig { ProcessId }` |
| `IOCTL_AEGIS_GET_ALERTS` | `0x802` | out | `AegisAlertBuffer { AlertCount, Alerts[32] }` |

`GET_ALERTS` is destructive by design — the driver resets its ring on every successful query, so each drain returns only alerts observed since the last one.

Device path: `\Device\Aegis0` → `\DosDevices\Aegis0`, opened by the client as `\\.\Aegis0`.

### Ring 3 — behavioral pipeline

A 250 ms loop: capture → extract → infer → fuse → act.

**`features.rs`** derives mean velocity, acceleration, and jerk from a window of `(x, y, t)` samples via finite differences, single-pass over `windows(2)` with no intermediate allocations. `click_interval_ms` is wired but inert — `RawMouseEvent` carries no button state yet.

**`ml_runtime.rs`** scores those kinematics into `[0.0, 1.0]`, where 1.0 is aimbot-consistent. The current heuristic keys on the aim-assist signature — near-zero jerk sustained at high velocity, i.e. inhumanly smooth tracking:

```rust
smoothness = 1.0 - min(jerk / (velocity + 1.0), 1.0)
```

This is a stand-in until a real ONNX/Tract model is loaded.

## Build & run

### Prerequisites

- Windows x64, Visual Studio + WDK
- Rust (edition 2024)
- Python 3 for the telemetry backend
- Test-signing mode: `bcdedit /set testsigning on` + reboot

### One-time driver project setup

`driver/AegisDriver.cpp` ships without a `.vcxproj` — WDK project files are bound to the exact local VS + WDK install, so they aren't checked in.

1. Create a **"Kernel Mode Driver, Empty (KMDF)"** project named `AegisDriver`.
2. Add the existing `driver/AegisDriver.cpp` and `shared/aegis_shared.h` (*Add Existing Item*, don't copy).
3. Build once as **Debug | x64** → produces `driver/x64/Debug/AegisDriver.sys`.

Re-run this build only when `AegisDriver.cpp` changes.

### Deploy

From an **elevated** terminal:

```bat
deploy.bat
```

It builds the Rust client in release, tears down any previously loaded `Aegis0` service, registers and starts the driver, and runs the client against the target PID (`1234` by default — edit `TARGET_PID` in the script).

To run the client by hand against a specific process:

```bat
client\target\release\aegis_client.exe <PID>
```

And the telemetry backend:

```bash
python backend/server.py
```

> [!CAUTION]
> `deploy.bat` loads a kernel driver — that is Ring 0 code execution. A bug here bugchecks the machine. Iterate inside a VM, not on your daily driver.

## Repository layout

| Path | Ring | Language | Role |
|---|---|---|---|
| [`driver/`](driver) | 0 | C++/WDK | Kernel driver: handle integrity, alert ring, decoy |
| [`client/`](client) | 3 | Rust | IOCTL broker, feature extraction, risk fusion |
| [`backend/`](backend) | 3 | Python | asyncio telemetry ingest |
| [`shared/`](shared) | — | C header | IOCTL protocol, authoritative struct layout |
| [`docs/`](docs) | — | — | Architecture & protocol notes |

Kernel constraints for anything landing in `driver/`: no STL, no exceptions, no RTTI; sensitive allocations from `NonPagedPoolNx`; `DriverEntry` / `Unload` / dispatch all at `PASSIVE_LEVEL`.

## Roadmap

- [ ] Replace the synthetic mouse sampler with a real `WM_INPUT` / low-level hook ring buffer
- [ ] Load an actual ONNX/Tract model in `ml_runtime.rs` and calibrate the threshold
- [ ] Capture click edges so `click_interval_ms` becomes a live feature
- [ ] Wire access detection (guard pages / PTE monitoring) onto the decoy allocation
- [ ] Define the telemetry frame format and vectorize backend analysis
- [ ] Implement enforcement in `Action::TerminateGame` — currently logs only, pending review
- [ ] Generate IOCTL codes from `aegis_shared.h` via bindgen/cc instead of hand-computing them
- [ ] Tighten the device ACL — `FILE_ANY_ACCESS` keeps the client-open path wide
- [ ] Request an officially assigned Ob callback altitude (`320000` is a prototype placeholder)

## License

No license file yet — all rights reserved by default. Open an issue if you want to use this.
