//! Aegis0 user-mode client (Ring 3).
//! IOCTL broker between the kernel driver and the Python telemetry backend.

mod telemetry;
mod features;
mod ml_runtime;
mod decision;

use std::ffi::c_void;
use std::io;
use std::mem::size_of;
use std::ptr::null_mut;
use std::thread;
use std::time::Duration;

use windows_sys::Win32::Foundation::{GetLastError, GENERIC_READ, GENERIC_WRITE, HANDLE, INVALID_HANDLE_VALUE};
use windows_sys::Win32::Storage::FileSystem::{
    CreateFileW, FILE_SHARE_READ, FILE_SHARE_WRITE, OPEN_EXISTING,
};
use windows_sys::Win32::System::IO::DeviceIoControl;

use decision::{evaluate_risk, Action};
use features::extract_features;
use ml_runtime::infer_behavior;
use telemetry::capture_mouse_events;

/// Win32 path to the driver's DOS symbolic link (`\\.\Aegis0`).
const AEGIS_DEVICE_PATH: &str = r"\\.\Aegis0";

/// CTL_CODE(0x8000, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS) — mirrors
/// `IOCTL_AEGIS_SET_PID` in shared/aegis_shared.h.
const IOCTL_AEGIS_SET_PID: u32 = 0x8000_2004;

/// CTL_CODE(0x8000, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS) — mirrors
/// `IOCTL_AEGIS_GET_ALERTS` in shared/aegis_shared.h. Hand-computed until
/// the build links against the shared header directly (bindgen/cc).
const IOCTL_AEGIS_GET_ALERTS: u32 = 0x8000_2008;

const AEGIS_MAX_ALERTS_PER_QUERY: usize = 32;

/// Mirrors `AegisTargetConfig` in shared/aegis_shared.h.
#[repr(C)]
#[derive(Debug, Clone, Copy)]
struct AegisTargetConfig {
    process_id: u32,
}

/// Mirrors `AegisKernelAlert` in shared/aegis_shared.h. Plain u32 pairs,
/// so `#[repr(C)]` byte layout matches the header's `pshpack1` version
/// exactly — sequential 4-byte fields need no padding either way.
#[repr(C)]
#[derive(Debug, Clone, Copy, Default)]
struct AegisKernelAlert {
    suspicious_process_id: u32,
    alert_type: u32,
}

/// Mirrors `AegisAlertBuffer` in shared/aegis_shared.h.
#[repr(C)]
#[derive(Debug, Clone, Copy)]
struct AegisAlertBuffer {
    alert_count: u32,
    alerts: [AegisKernelAlert; AEGIS_MAX_ALERTS_PER_QUERY],
}

impl Default for AegisAlertBuffer {
    fn default() -> Self {
        Self {
            alert_count: 0,
            alerts: [AegisKernelAlert::default(); AEGIS_MAX_ALERTS_PER_QUERY],
        }
    }
}

/// Encode a Rust `&str` as a NUL-terminated UTF-16 buffer for the `*W` APIs.
fn wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain(std::iter::once(0)).collect()
}

/// Open a handle to the Aegis0 device.
fn open_device() -> io::Result<HANDLE> {
    let path = wide(AEGIS_DEVICE_PATH);

    // SAFETY: `path` is NUL-terminated and outlives the call; all other args
    // are plain scalars or null. The returned handle is validated below.
    let handle = unsafe {
        CreateFileW(
            path.as_ptr(),
            GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            null_mut(),
            OPEN_EXISTING,
            0,
            null_mut(),
        )
    };

    if handle == INVALID_HANDLE_VALUE {
        // SAFETY: no intervening Win32 call clobbered the thread's last error.
        return Err(io::Error::from_raw_os_error(unsafe { GetLastError() } as i32));
    }

    Ok(handle)
}

/// Latches the process to protect via `IOCTL_AEGIS_SET_PID`.
fn set_protected_pid(handle: HANDLE, pid: u32) -> io::Result<()> {
    let cfg = AegisTargetConfig { process_id: pid };
    let mut bytes_returned: u32 = 0;

    // SAFETY: `handle` is a valid, open device handle; `cfg` is a valid,
    // fully-initialized `AegisTargetConfig` for the duration of the call.
    let ok = unsafe {
        DeviceIoControl(
            handle,
            IOCTL_AEGIS_SET_PID,
            &cfg as *const _ as *const c_void,
            size_of::<AegisTargetConfig>() as u32,
            null_mut(),
            0,
            &mut bytes_returned,
            null_mut(),
        )
    };

    if ok == 0 {
        // SAFETY: no intervening Win32 call clobbered the thread's last error.
        return Err(io::Error::from_raw_os_error(unsafe { GetLastError() } as i32));
    }

    Ok(())
}

/// Drains pending kernel handle-hijack alerts via `IOCTL_AEGIS_GET_ALERTS`.
/// Returns the alert count observed since the last drain (the driver
/// resets its ring on every successful query).
fn query_kernel_alerts(handle: HANDLE) -> io::Result<u32> {
    let mut out = AegisAlertBuffer::default();
    let mut bytes_returned: u32 = 0;

    // SAFETY: `handle` is a valid, open device handle; `out` is a
    // stack-allocated buffer sized to exactly match the driver's
    // IOCTL_AEGIS_GET_ALERTS output contract (`AegisAlertBuffer`).
    let ok = unsafe {
        DeviceIoControl(
            handle,
            IOCTL_AEGIS_GET_ALERTS,
            null_mut(),
            0,
            &mut out as *mut _ as *mut c_void,
            size_of::<AegisAlertBuffer>() as u32,
            &mut bytes_returned,
            null_mut(),
        )
    };

    if ok == 0 {
        // SAFETY: no intervening Win32 call clobbered the thread's last error.
        return Err(io::Error::from_raw_os_error(unsafe { GetLastError() } as i32));
    }

    Ok(out.alert_count)
}

/// Capture → extract → infer → fuse-with-kernel-alerts → act. Runs for the
/// life of the process; the device handle is reclaimed by the OS on exit.
fn run(handle: HANDLE) -> ! {
    loop {
        let events = capture_mouse_events();
        let mouse_features = extract_features(&events);
        let ml_confidence = infer_behavior(&mouse_features);

        let kernel_alerts = query_kernel_alerts(handle).unwrap_or_else(|e| {
            eprintln!("aegis_client: alert query failed: {e}");
            0
        });

        match evaluate_risk(ml_confidence, kernel_alerts) {
            Action::TerminateGame => {
                // TODO: actually terminate the protected process; logging
                // only until enforcement is reviewed and approved.
                eprintln!(
                    "aegis_client: TerminateGame (ml_confidence={ml_confidence:.3}, kernel_alerts={kernel_alerts})"
                );
            }
            Action::Monitor => {}
        }

        thread::sleep(Duration::from_millis(250));
    }
}

/// `argv[1]`, if present, is the PID to protect (e.g. `aegis_client.exe 1234`).
fn target_pid_arg() -> Option<u32> {
    std::env::args().nth(1)?.parse().ok()
}

fn main() {
    match open_device() {
        Ok(handle) => {
            println!("aegis_client: device handle acquired");

            if let Some(pid) = target_pid_arg() {
                match set_protected_pid(handle, pid) {
                    Ok(()) => println!("aegis_client: IOCTL_AEGIS_SET_PID succeeded (pid={pid})"),
                    Err(e) => eprintln!("aegis_client: IOCTL_AEGIS_SET_PID failed: {e}"),
                }
            }

            run(handle);
        }
        Err(e) => {
            eprintln!("aegis_client: open failed: {e}");
        }
    }
}
