// DriverEntry.c — KMDF 非 PnP 控制设备 + IOCTL 分发 + 进程回调。
#include "NetPen.h"

DRIVER_INITIALIZE DriverEntry;

static VOID NTAPI NetPenProcessNotifyRoutine(
    _Inout_ PEPROCESS process,
    _In_ HANDLE processId,
    _Inout_opt_ PPS_CREATE_NOTIFY_INFO createInfo)
{
    if (createInfo) {
        NetPenProcessNotify(process,
                            (ULONG)(ULONG_PTR)processId,
                            (ULONG)(ULONG_PTR)createInfo->ParentProcessId,
                            createInfo->ImageFileName,
                            createInfo->CommandLine,
                            TRUE);
    } else {
        NetPenProcessNotify(NULL, (ULONG)(ULONG_PTR)processId, 0, NULL, NULL, FALSE);
    }
}

VOID NetPenEvtIoDeviceControl(
    _In_ WDFQUEUE queue,
    _In_ WDFREQUEST request,
    _In_ size_t outputBufferLength,
    _In_ size_t inputBufferLength,
    _In_ ULONG ioControlCode)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG_PTR info = 0;
    void* inBuf = NULL;
    void* outBuf = NULL;
    size_t inSize = 0, outSize = 0;
    UNREFERENCED_PARAMETER(queue);

    switch (ioControlCode) {
    case NETPEN_IOCTL_SET_POLICY: {
        NETPEN_POLICY* policy = NULL;
        status = WdfRequestRetrieveInputBuffer(request, sizeof(NETPEN_POLICY), (PVOID*)&policy, &inSize);
        if (NT_SUCCESS(status)) status = NetPenSetPolicy(policy);
        break;
    }
    case NETPEN_IOCTL_CLEAR_POLICY:
        NetPenClearPolicy();
        break;
    case NETPEN_IOCTL_BIND_PROCESS: {
        NETPEN_BIND_PROCESS* bind = NULL;
        status = WdfRequestRetrieveInputBuffer(request, sizeof(NETPEN_BIND_PROCESS), (PVOID*)&bind, &inSize);
        if (NT_SUCCESS(status)) status = NetPenBindProcess(bind->pid, bind->policyId);
        break;
    }
    case NETPEN_IOCTL_LOOKUP_FLOW: {
        NETPEN_LOOKUP_REQUEST* req = NULL;
        NETPEN_FLOW_INFO* flow = NULL;
        status = WdfRequestRetrieveInputBuffer(request, sizeof(NETPEN_LOOKUP_REQUEST), (PVOID*)&req, &inSize);
        if (!NT_SUCCESS(status)) break;
        status = WdfRequestRetrieveOutputBuffer(request, sizeof(NETPEN_FLOW_INFO), (PVOID*)&flow, &outSize);
        if (!NT_SUCCESS(status)) break;
        status = NetPenFlowLookup(&req->key, flow);
        if (NT_SUCCESS(status)) info = sizeof(NETPEN_FLOW_INFO);
        break;
    }
    case NETPEN_IOCTL_LOOKUP_PROCESS: {
        NETPEN_PROCESS_QUERY* req = NULL;
        NETPEN_PROCESS_INFO* infoOut = NULL;
        status = WdfRequestRetrieveInputBuffer(request, sizeof(NETPEN_PROCESS_QUERY), (PVOID*)&req, &inSize);
        if (!NT_SUCCESS(status)) break;
        status = WdfRequestRetrieveOutputBuffer(request, sizeof(NETPEN_PROCESS_INFO), (PVOID*)&infoOut, &outSize);
        if (!NT_SUCCESS(status)) break;
        status = NetPenLookupProcess(req->pid, infoOut);
        if (NT_SUCCESS(status)) info = sizeof(NETPEN_PROCESS_INFO);
        break;
    }
    case NETPEN_IOCTL_SET_REDIRECT: {
        NETPEN_REDIRECT_CONFIG* cfg = NULL;
        status = WdfRequestRetrieveInputBuffer(request, sizeof(NETPEN_REDIRECT_CONFIG), (PVOID*)&cfg, &inSize);
        if (NT_SUCCESS(status)) status = NetPenSetRedirect(cfg);
        break;
    }
    case NETPEN_IOCTL_GET_STATS: {
        NETPEN_STATS* stats = NULL;
        status = WdfRequestRetrieveOutputBuffer(request, sizeof(NETPEN_STATS), (PVOID*)&stats, &outSize);
        if (NT_SUCCESS(status)) {
            NetPenGetStats(stats);
            info = sizeof(NETPEN_STATS);
        }
        break;
    }
    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }
    UNREFERENCED_PARAMETER(inBuf);
    UNREFERENCED_PARAMETER(outBuf);
    UNREFERENCED_PARAMETER(outSize);
    UNREFERENCED_PARAMETER(inputBufferLength);
    UNREFERENCED_PARAMETER(outputBufferLength);
    WdfRequestCompleteWithInformation(request, status, info);
}

static NTSTATUS NetPenCreateControlDevice(_In_ WDFDRIVER driver)
{
    NTSTATUS status;
    PWDFDEVICE_INIT init = NULL;
    WDFDEVICE device = NULL;
    WDFQUEUE queue = NULL;
    WDF_IO_QUEUE_CONFIG queueConfig;
    DECLARE_CONST_UNICODE_STRING(ntName, NETPEN_DEVICE_NAME);
    DECLARE_CONST_UNICODE_STRING(dosName, NETPEN_DOS_NAME);

    // 仅 SYSTEM/Administrators 可打开，普通用户无法改策略或查流表。
    init = WdfControlDeviceInitAllocate(driver, &SDDL_DEVOBJ_SYS_ALL_ADM_ALL);
    if (!init) return STATUS_INSUFFICIENT_RESOURCES;

    WdfDeviceInitSetDeviceType(init, FILE_DEVICE_NETWORK);
    WdfDeviceInitSetIoType(init, WdfDeviceIoBuffered);
    WdfDeviceInitSetCharacteristics(init, FILE_DEVICE_SECURE_OPEN, FALSE);
    status = WdfDeviceInitAssignName(init, &ntName);
    if (!NT_SUCCESS(status)) goto Exit;

    status = WdfDeviceCreate(&init, WDF_NO_OBJECT_ATTRIBUTES, &device);
    if (!NT_SUCCESS(status)) goto Exit;   // 成功后 init 由框架接管

    status = WdfDeviceCreateSymbolicLink(device, &dosName);
    if (!NT_SUCCESS(status)) goto Exit;

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
    queueConfig.EvtIoDeviceControl = NetPenEvtIoDeviceControl;
    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, &queue);
    if (!NT_SUCCESS(status)) goto Exit;

    g_NetPen.device = device;
    g_NetPen.wdmDevice = WdfDeviceWdmGetDeviceObject(device);
    WdfControlFinishInitializing(device);
    return STATUS_SUCCESS;

Exit:
    if (init) WdfDeviceInitFree(init);
    return status;
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT driverObject, _In_ PUNICODE_STRING registryPath)
{
    NTSTATUS status;
    WDF_DRIVER_CONFIG config;
    WDFDRIVER driver = NULL;

    WDF_DRIVER_CONFIG_INIT(&config, WDF_NO_EVENT_CALLBACK);
    config.DriverInitFlags = WdfDriverInitNonPnpDriver;
    config.EvtDriverUnload = NetPenEvtDriverUnload;

    status = WdfDriverCreate(driverObject, registryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, &driver);
    if (!NT_SUCCESS(status)) return status;

    NetPenStateInit();
    status = NetPenCreateControlDevice(driver);
    if (!NT_SUCCESS(status)) return status;

    status = PsSetCreateProcessNotifyRoutineEx(NetPenProcessNotifyRoutine, FALSE);
    if (!NT_SUCCESS(status)) return status;
    g_NetPen.processNotifyActive = TRUE;

    status = NetPenRegisterCallouts(g_NetPen.wdmDevice);
    if (!NT_SUCCESS(status)) return status;

    return STATUS_SUCCESS;
}

VOID NetPenEvtDriverUnload(_In_ WDFDRIVER driver)
{
    UNREFERENCED_PARAMETER(driver);
    NetPenUnregisterCallouts();
    if (g_NetPen.processNotifyActive) {
        PsSetCreateProcessNotifyRoutineEx(NetPenProcessNotifyRoutine, TRUE);
        g_NetPen.processNotifyActive = FALSE;
    }
    NetPenStateCleanup();
}
