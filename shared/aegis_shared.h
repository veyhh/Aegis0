/*
 * aegis_shared.h — Aegis0 IOCTL protocol.
 * Shared contract between the kernel driver (Ring 0) and the Rust client (Ring 3).
 * Layout here is authoritative; the Rust side must mirror it with #[repr(C)].
 */
#ifndef AEGIS_SHARED_H
#define AEGIS_SHARED_H

#ifdef _KERNEL_MODE
#include <ntifs.h>
#else
#include <Windows.h>
#include <winioctl.h>
#endif

/* ── Device naming ─────────────────────────────────────────── */
#define AEGIS_DEVICE_NAME       L"\\Device\\Aegis0"
#define AEGIS_DOS_DEVICE_NAME   L"\\DosDevices\\Aegis0"

/* ── IOCTL codes ───────────────────────────────────────────────
 * Custom device type (0x8000+) per Windows convention.
 * FILE_ANY_ACCESS keeps the client-open path narrow; tighten later.
 */
#define AEGIS_DEVICE_TYPE       0x8000u

#define IOCTL_AEGIS_PING \
    CTL_CODE(AEGIS_DEVICE_TYPE, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_AEGIS_SET_PID \
    CTL_CODE(AEGIS_DEVICE_TYPE, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_AEGIS_GET_ALERTS \
    CTL_CODE(AEGIS_DEVICE_TYPE, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* ── Shared payloads ───────────────────────────────────────────
 * Fixed-width types + explicit packing so Ring 0 / Ring 3 agree byte-for-byte.
 */
#include <pshpack1.h>

typedef struct _AegisTargetConfig {
    ULONG ProcessId;
} AegisTargetConfig;

/* AlertType values */
#define AEGIS_ALERT_HANDLE_DUPLICATE 1u

typedef struct _AegisKernelAlert {
    ULONG SuspiciousProcessId;
    ULONG AlertType;
} AegisKernelAlert;

/* Max alerts returned per IOCTL_AEGIS_GET_ALERTS call. Output buffer layout:
 * [ULONG AlertCount][AegisKernelAlert Alerts[AEGIS_MAX_ALERTS_PER_QUERY]]
 */
#define AEGIS_MAX_ALERTS_PER_QUERY 32u

typedef struct _AegisAlertBuffer {
    ULONG AlertCount;
    AegisKernelAlert Alerts[AEGIS_MAX_ALERTS_PER_QUERY];
} AegisAlertBuffer;

#include <poppack.h>

#endif /* AEGIS_SHARED_H */
