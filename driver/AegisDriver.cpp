/*
 * AegisDriver.cpp — Aegis0 Ring 0 kernel driver entry & IOCTL dispatch skeleton.
 *
 * Constraints: no STL, no exceptions, no RTTI. IRQL: DriverEntry / Unload /
 * DEVICE_CONTROL dispatch all run at PASSIVE_LEVEL. Sensitive allocations must
 * come from NonPagedPoolNx.
 */
#include <ntifs.h>

#define _KERNEL_MODE
#include "../shared/aegis_shared.h"

DRIVER_INITIALIZE DriverEntry;
DRIVER_UNLOAD     AegisUnload;

_Dispatch_type_(IRP_MJ_CREATE)
_Dispatch_type_(IRP_MJ_CLOSE)
DRIVER_DISPATCH AegisCreateClose;

_Dispatch_type_(IRP_MJ_DEVICE_CONTROL)
DRIVER_DISPATCH AegisDeviceControl;

OB_PREOP_CALLBACK_STATUS
AegisPreOpenProcessOperation(_In_ PVOID RegistrationContext, _Inout_ POB_PRE_OPERATION_INFORMATION OperationInformation);

/* Module-scope so the unload path can tear down what DriverEntry built. */
static UNICODE_STRING g_DosDeviceName;

/* PID of the currently protected game process. 0 == no target latched.
 * Written only from AegisDeviceControl (PASSIVE_LEVEL, one IOCTL at a time
 * in practice); read from the Ob callback which may run at higher IRQL on
 * an arbitrary thread. A HANDLE-sized value is naturally atomic on the
 * supported architectures, so plain load/store is sufficient here — no
 * lock is taken in the callback path by design (must stay fast, no waits).
 */
static volatile HANDLE g_ProtectedProcessId = NULL;

/* Ob registration handle; non-NULL once ObRegisterCallbacks succeeds. */
static PVOID g_RegistrationHandle = NULL;

/* ── Kernel alert log ─────────────────────────────────────────────
 * Handle-hijack attempts observed by the Ob callback, drained by the
 * Rust client via IOCTL_AEGIS_GET_ALERTS. Fixed-size ring: the callback
 * runs on arbitrary threads up to DISPATCH_LEVEL and must never block or
 * allocate, so this is a preallocated array behind a spinlock.
 */
static AegisKernelAlert g_AlertLog[AEGIS_MAX_ALERTS_PER_QUERY];
static ULONG            g_AlertWriteIndex = 0;
static ULONG            g_KernelAlertCount = 0;
static KSPIN_LOCK        g_AlertLock;

/* ── Decoy (honeypot) ─────────────────────────────────────────────
 * A fake entity record shaped like plausible game state. Cheats that
 * pattern-scan process memory for health/position floats will find this
 * before anything real; a future pass wires access detection (guard
 * pages / PTE monitoring) on top of this allocation.
 */
typedef struct _FakeEntityList {
    FLOAT FakeHealth;
    FLOAT FakeX;
    FLOAT FakeY;
    FLOAT FakeZ;
} FakeEntityList, *PFakeEntityList;

#define AEGIS_DECOY_POOL_TAG 'ySgA' /* "AgSy" */

static PFakeEntityList g_FakeEntityList = NULL;

/* ── CREATE / CLOSE ─────────────────────────────────────────────
 * IRQL == PASSIVE_LEVEL. Accept the handle open/close; no state yet.
 */
NTSTATUS
AegisCreateClose(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);

    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

/* ── DEVICE_CONTROL dispatch ────────────────────────────────────
 * IRQL == PASSIVE_LEVEL. METHOD_BUFFERED: in/out share SystemBuffer.
 */
NTSTATUS
AegisDeviceControl(_In_ PDEVICE_OBJECT DeviceObject, _Inout_ PIRP Irp)
{
    UNREFERENCED_PARAMETER(DeviceObject);

    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR bytes = 0;

    const ULONG code   = stack->Parameters.DeviceIoControl.IoControlCode;
    const ULONG inLen  = stack->Parameters.DeviceIoControl.InputBufferLength;
    PVOID       buffer = Irp->AssociatedIrp.SystemBuffer;

    switch (code) {
    case IOCTL_AEGIS_PING:
        status = STATUS_SUCCESS;
        break;

    case IOCTL_AEGIS_SET_PID:
        if (inLen >= sizeof(AegisTargetConfig) && buffer != NULL) {
            const AegisTargetConfig* cfg = (const AegisTargetConfig*)buffer;
            g_ProtectedProcessId = (HANDLE)(ULONG_PTR)cfg->ProcessId;
            KdPrint(("Aegis0: protected PID set to %lu\n", cfg->ProcessId));
            status = STATUS_SUCCESS;
        } else {
            status = STATUS_BUFFER_TOO_SMALL;
        }
        break;

    case IOCTL_AEGIS_GET_ALERTS:
    {
        const ULONG outLen = stack->Parameters.DeviceIoControl.OutputBufferLength;
        if (outLen < sizeof(AegisAlertBuffer) || buffer == NULL) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }

        AegisAlertBuffer* out = (AegisAlertBuffer*)buffer;
        KIRQL oldIrql;
        KeAcquireSpinLock(&g_AlertLock, &oldIrql);

        ULONG count = g_KernelAlertCount;
        if (count > AEGIS_MAX_ALERTS_PER_QUERY) {
            count = AEGIS_MAX_ALERTS_PER_QUERY;
        }

        /* Oldest-first: writer index minus count, wrapped. */
        ULONG startIndex = (g_AlertWriteIndex + AEGIS_MAX_ALERTS_PER_QUERY - count) % AEGIS_MAX_ALERTS_PER_QUERY;
        for (ULONG i = 0; i < count; i++) {
            out->Alerts[i] = g_AlertLog[(startIndex + i) % AEGIS_MAX_ALERTS_PER_QUERY];
        }
        out->AlertCount = count;

        /* Drained: reset the log so the next query only sees new alerts. */
        g_KernelAlertCount = 0;
        g_AlertWriteIndex = 0;

        KeReleaseSpinLock(&g_AlertLock, oldIrql);

        bytes = sizeof(AegisAlertBuffer);
        status = STATUS_SUCCESS;
        break;
    }

    default:
        break;
    }

    Irp->IoStatus.Status = status;
    Irp->IoStatus.Information = bytes;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return status;
}

/* Records a kernel alert into the ring log for the client to drain via
 * IOCTL_AEGIS_GET_ALERTS. Callable from any IRQL <= DISPATCH_LEVEL.
 */
static VOID
AegisRecordAlert(_In_ ULONG SuspiciousProcessId, _In_ ULONG AlertType)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&g_AlertLock, &oldIrql);

    g_AlertLog[g_AlertWriteIndex].SuspiciousProcessId = SuspiciousProcessId;
    g_AlertLog[g_AlertWriteIndex].AlertType = AlertType;
    g_AlertWriteIndex = (g_AlertWriteIndex + 1) % AEGIS_MAX_ALERTS_PER_QUERY;

    if (g_KernelAlertCount < AEGIS_MAX_ALERTS_PER_QUERY) {
        g_KernelAlertCount++;
    }

    KeReleaseSpinLock(&g_AlertLock, oldIrql);
}

/* ── Ob pre-operation callback ─────────────────────────────────
 * IRQL <= DISPATCH_LEVEL, arbitrary thread context. No paged memory
 * touched, no blocking calls — this is on the hot path of every handle
 * open/duplicate against a process object system-wide.
 */
OB_PREOP_CALLBACK_STATUS
AegisPreOpenProcessOperation(_In_ PVOID RegistrationContext, _Inout_ POB_PRE_OPERATION_INFORMATION OperationInformation)
{
    UNREFERENCED_PARAMETER(RegistrationContext);

    if (OperationInformation->ObjectType != *PsProcessType) {
        return OB_PREOP_SUCCESS;
    }

    HANDLE protectedPid = g_ProtectedProcessId;
    if (protectedPid == NULL) {
        return OB_PREOP_SUCCESS;
    }

    PEPROCESS targetProcess = (PEPROCESS)OperationInformation->Object;
    if (PsGetProcessId(targetProcess) != protectedPid) {
        return OB_PREOP_SUCCESS;
    }

    /* Never strip our own kernel-mode pre-existing handles. */
    if (OperationInformation->KernelHandle) {
        return OB_PREOP_SUCCESS;
    }

    if (OperationInformation->Operation == OB_OPERATION_HANDLE_CREATE) {
        OperationInformation->Parameters->CreateHandleInformation.DesiredAccess &=
            ~(PROCESS_VM_READ | PROCESS_VM_WRITE);
    } else if (OperationInformation->Operation == OB_OPERATION_HANDLE_DUPLICATE) {
        OperationInformation->Parameters->DuplicateHandleInformation.DesiredAccess &=
            ~(PROCESS_VM_READ | PROCESS_VM_WRITE);

        /* Duplicate is the notable path: it lets a process inherit access
         * via a handle someone else already opened, sidestepping our
         * CREATE-time check entirely. TargetProcess is who would end up
         * holding the (now-stripped) handle — that's the foreign process
         * to flag, not us. Strip-and-log, not silent-drop: the Rust
         * client fuses this signal with the ML score in decision.rs. */
        PEPROCESS suspiciousProcess = (PEPROCESS)OperationInformation->Parameters->DuplicateHandleInformation.TargetProcess;
        if (suspiciousProcess != NULL) {
            HANDLE suspiciousPid = PsGetProcessId(suspiciousProcess);
            KdPrint(("Aegis0: handle-duplicate on protected PID %p by PID %p\n", protectedPid, suspiciousPid));
            AegisRecordAlert((ULONG)(ULONG_PTR)suspiciousPid, AEGIS_ALERT_HANDLE_DUPLICATE);
        }
    }

    return OB_PREOP_SUCCESS;
}

/* ── Unload ─────────────────────────────────────────────────────
 * IRQL == PASSIVE_LEVEL. Reverse of DriverEntry: callbacks, symlink, device.
 */
VOID
AegisUnload(_In_ PDRIVER_OBJECT DriverObject)
{
    if (g_RegistrationHandle != NULL) {
        ObUnRegisterCallbacks(g_RegistrationHandle);
        g_RegistrationHandle = NULL;
    }

    if (g_FakeEntityList != NULL) {
        ExFreePoolWithTag(g_FakeEntityList, AEGIS_DECOY_POOL_TAG);
        g_FakeEntityList = NULL;
    }

    IoDeleteSymbolicLink(&g_DosDeviceName);

    if (DriverObject->DeviceObject != NULL) {
        IoDeleteDevice(DriverObject->DeviceObject);
    }
}

/* ── DriverEntry ────────────────────────────────────────────────
 * IRQL == PASSIVE_LEVEL.
 */
NTSTATUS
DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath)
{
    UNREFERENCED_PARAMETER(RegistryPath);

    KeInitializeSpinLock(&g_AlertLock);

    UNICODE_STRING deviceName;
    RtlInitUnicodeString(&deviceName, AEGIS_DEVICE_NAME);
    RtlInitUnicodeString(&g_DosDeviceName, AEGIS_DOS_DEVICE_NAME);

    PDEVICE_OBJECT deviceObject = NULL;
    NTSTATUS status = IoCreateDevice(
        DriverObject,
        0,                      /* no device extension yet */
        &deviceName,
        FILE_DEVICE_UNKNOWN,
        FILE_DEVICE_SECURE_OPEN,
        FALSE,                  /* not exclusive */
        &deviceObject);

    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = IoCreateSymbolicLink(&g_DosDeviceName, &deviceName);
    if (!NT_SUCCESS(status)) {
        IoDeleteDevice(deviceObject);
        return status;
    }

    DriverObject->DriverUnload = AegisUnload;
    DriverObject->MajorFunction[IRP_MJ_CREATE]         = AegisCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]          = AegisCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = AegisDeviceControl;

    /* METHOD_BUFFERED path: no direct-I/O or neither-I/O flags set. */
    deviceObject->Flags &= ~DO_DEVICE_INITIALIZING;

    OB_OPERATION_REGISTRATION obOperation = { 0 };
    obOperation.ObjectType = PsProcessType;
    obOperation.Operations = OB_OPERATION_HANDLE_CREATE | OB_OPERATION_HANDLE_DUPLICATE;
    obOperation.PreOperation = AegisPreOpenProcessOperation;
    obOperation.PostOperation = NULL;

    OB_CALLBACK_REGISTRATION obRegistration = { 0 };
    obRegistration.Version = OB_FLT_REGISTRATION_VERSION;
    obRegistration.OperationRegistrationCount = 1;
    /* Prototype altitude only — production drivers must request an
     * officially assigned altitude from Microsoft to avoid collisions
     * with other registered minifilters/Ob callbacks. */
    RtlInitUnicodeString(&obRegistration.Altitude, L"320000");
    obRegistration.RegistrationContext = NULL;
    obRegistration.OperationRegistration = &obOperation;

    status = ObRegisterCallbacks(&obRegistration, &g_RegistrationHandle);
    if (!NT_SUCCESS(status)) {
        IoDeleteSymbolicLink(&g_DosDeviceName);
        IoDeleteDevice(deviceObject);
        return status;
    }

    /* Decoy allocation. NonPagedPoolNx: must survive inspection at any
     * IRQL and never itself become a stripped-down soft target. Failure
     * here is non-fatal to core protection, so we log and continue. */
    g_FakeEntityList = (PFakeEntityList)ExAllocatePool2(
        POOL_FLAG_NON_PAGED, sizeof(FakeEntityList), AEGIS_DECOY_POOL_TAG);
    if (g_FakeEntityList != NULL) {
        g_FakeEntityList->FakeHealth = 100.0f;
        g_FakeEntityList->FakeX = 1024.0f;
        g_FakeEntityList->FakeY = 2048.0f;
        g_FakeEntityList->FakeZ = 64.0f;
    } else {
        KdPrint(("Aegis0: decoy allocation failed, continuing without honeypot\n"));
    }

    return STATUS_SUCCESS;
}
