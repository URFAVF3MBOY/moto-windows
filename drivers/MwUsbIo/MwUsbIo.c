#include <ntddk.h>
#include <wdmsec.h>

#define IOCTL_MWUSBIO_MAP CTL_CODE(FILE_DEVICE_UNKNOWN, 0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct { ULONG64 Phys; ULONG Size; ULONG Pad; } MWUSBIO_MAP_IN;
typedef struct { ULONG64 UserVa; } MWUSBIO_MAP_OUT;

static const struct { ULONG64 base; ULONG size; } g_ranges[] = {
    { 0x11210000, 0x10000 },
    { 0x11e40000, 0x10000 },
    { 0x11036000, 0x1000 },
    { 0x10000000, 0x1000 },
};

#define MAX_MAPS 16
typedef struct { PVOID kva; PMDL mdl; PVOID uva; SIZE_T size; } MAPPING;
typedef struct { MAPPING m[MAX_MAPS]; ULONG n; } FILE_CTX;

static UNICODE_STRING g_link = RTL_CONSTANT_STRING(L"\\DosDevices\\MwUsbIo");

static void unmap_all(FILE_CTX *c)
{
    for (ULONG i = 0; i < c->n; i++) {
        if (c->m[i].uva) MmUnmapLockedPages(c->m[i].uva, c->m[i].mdl);
        IoFreeMdl(c->m[i].mdl);
        MmUnmapIoSpace(c->m[i].kva, c->m[i].size);
    }
    c->n = 0;
}

static NTSTATUS map_range(FILE_CTX *c, const MWUSBIO_MAP_IN *in, MWUSBIO_MAP_OUT *out)
{
    BOOLEAN ok = FALSE;
    for (ULONG i = 0; i < ARRAYSIZE(g_ranges); i++)
        if (in->Phys >= g_ranges[i].base && in->Size && in->Size <= g_ranges[i].size &&
            in->Phys + in->Size <= g_ranges[i].base + g_ranges[i].size)
            ok = TRUE;
    if (!ok || (in->Phys & (PAGE_SIZE - 1))) return STATUS_ACCESS_DENIED;
    if (c->n >= MAX_MAPS) return STATUS_INSUFFICIENT_RESOURCES;

    PHYSICAL_ADDRESS pa; pa.QuadPart = (LONGLONG)in->Phys;
    SIZE_T size = ROUND_TO_PAGES(in->Size);
    PVOID kva = MmMapIoSpaceEx(pa, size, PAGE_READWRITE | PAGE_NOCACHE);
    if (!kva) return STATUS_INSUFFICIENT_RESOURCES;
    PMDL mdl = IoAllocateMdl(kva, (ULONG)size, FALSE, FALSE, NULL);
    if (!mdl) { MmUnmapIoSpace(kva, size); return STATUS_INSUFFICIENT_RESOURCES; }
    MmBuildMdlForNonPagedPool(mdl);
    PVOID uva = NULL;
    __try {
        uva = MmMapLockedPagesSpecifyCache(mdl, UserMode, MmNonCached, NULL, FALSE, NormalPagePriority | MdlMappingNoExecute);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        uva = NULL;
    }
    if (!uva) { IoFreeMdl(mdl); MmUnmapIoSpace(kva, size); return STATUS_INSUFFICIENT_RESOURCES; }
    c->m[c->n].kva = kva; c->m[c->n].mdl = mdl; c->m[c->n].uva = uva; c->m[c->n].size = size; c->n++;
    out->UserVa = (ULONG64)(ULONG_PTR)uva;
    return STATUS_SUCCESS;
}

static NTSTATUS complete(PIRP irp, NTSTATUS st, ULONG_PTR info)
{
    irp->IoStatus.Status = st;
    irp->IoStatus.Information = info;
    IoCompleteRequest(irp, IO_NO_INCREMENT);
    return st;
}

static NTSTATUS on_create(PDEVICE_OBJECT dev, PIRP irp)
{
    UNREFERENCED_PARAMETER(dev);
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(irp);
    FILE_CTX *c = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(FILE_CTX), 'oiUM');
    if (!c) return complete(irp, STATUS_INSUFFICIENT_RESOURCES, 0);
    s->FileObject->FsContext = c;
    return complete(irp, STATUS_SUCCESS, 0);
}

static NTSTATUS on_cleanup(PDEVICE_OBJECT dev, PIRP irp)
{
    UNREFERENCED_PARAMETER(dev);
    FILE_CTX *c = IoGetCurrentIrpStackLocation(irp)->FileObject->FsContext;
    if (c) unmap_all(c);
    return complete(irp, STATUS_SUCCESS, 0);
}

static NTSTATUS on_close(PDEVICE_OBJECT dev, PIRP irp)
{
    UNREFERENCED_PARAMETER(dev);
    PFILE_OBJECT f = IoGetCurrentIrpStackLocation(irp)->FileObject;
    if (f->FsContext) { ExFreePoolWithTag(f->FsContext, 'oiUM'); f->FsContext = NULL; }
    return complete(irp, STATUS_SUCCESS, 0);
}

static NTSTATUS on_ioctl(PDEVICE_OBJECT dev, PIRP irp)
{
    UNREFERENCED_PARAMETER(dev);
    PIO_STACK_LOCATION s = IoGetCurrentIrpStackLocation(irp);
    FILE_CTX *c = s->FileObject->FsContext;
    if (s->Parameters.DeviceIoControl.IoControlCode != IOCTL_MWUSBIO_MAP || !c)
        return complete(irp, STATUS_INVALID_DEVICE_REQUEST, 0);
    if (s->Parameters.DeviceIoControl.InputBufferLength < sizeof(MWUSBIO_MAP_IN) ||
        s->Parameters.DeviceIoControl.OutputBufferLength < sizeof(MWUSBIO_MAP_OUT))
        return complete(irp, STATUS_BUFFER_TOO_SMALL, 0);
    MWUSBIO_MAP_IN in = *(MWUSBIO_MAP_IN *)irp->AssociatedIrp.SystemBuffer;
    MWUSBIO_MAP_OUT out = { 0 };
    NTSTATUS st = map_range(c, &in, &out);
    if (NT_SUCCESS(st)) *(MWUSBIO_MAP_OUT *)irp->AssociatedIrp.SystemBuffer = out;
    return complete(irp, st, NT_SUCCESS(st) ? sizeof(out) : 0);
}

static void on_unload(PDRIVER_OBJECT drv)
{
    IoDeleteSymbolicLink(&g_link);
    if (drv->DeviceObject) IoDeleteDevice(drv->DeviceObject);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    UNREFERENCED_PARAMETER(reg);
    UNICODE_STRING name = RTL_CONSTANT_STRING(L"\\Device\\MwUsbIo");
    UNICODE_STRING sddl = RTL_CONSTANT_STRING(L"D:P(A;;GA;;;SY)(A;;GA;;;BA)");
    static const GUID cls = { 0x6d77757a, 0x7362, 0x696f, { 0x8d, 0x55, 0x11, 0x21, 0x00, 0x00, 0x68, 0x55 } };
    PDEVICE_OBJECT dev;
    NTSTATUS st = IoCreateDeviceSecure(drv, 0, &name, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE,
                                       &sddl, &cls, &dev);
    if (!NT_SUCCESS(st)) return st;
    st = IoCreateSymbolicLink(&g_link, &name);
    if (!NT_SUCCESS(st)) { IoDeleteDevice(dev); return st; }
    drv->MajorFunction[IRP_MJ_CREATE] = on_create;
    drv->MajorFunction[IRP_MJ_CLEANUP] = on_cleanup;
    drv->MajorFunction[IRP_MJ_CLOSE] = on_close;
    drv->MajorFunction[IRP_MJ_DEVICE_CONTROL] = on_ioctl;
    drv->DriverUnload = on_unload;
    return STATUS_SUCCESS;
}
