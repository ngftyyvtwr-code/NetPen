// Callout.c — WFP callout 注册与分类函数（协议 v2：增加连接重定向）。
//
//  - ALE_AUTH_CONNECT_V4/V6：Block 规则直接阻断；Proxy 规则对非 DNS 的 UDP 丢弃，
//    其余放行（TCP 与 UDP 53 由重定向层接管）。
//  - ALE_FLOW_ESTABLISHED_V4/V6：旧兼容模式打五元组标签。
//  - ALE_CONNECT_REDIRECT_V4/V6：Proxy 的 TCP 重定向到 127.0.0.1:relayTcpPort，
//    UDP 53 重定向到 127.0.0.1:relayDnsPort；回环、relay 自身与已重定向的连接放行。
#include "NetPen.h"

#ifndef IPPROTO_TCP
#define IPPROTO_TCP 6
#endif
#ifndef IPPROTO_UDP
#define IPPROTO_UDP 17
#endif

// {7A3F0E21-5B4C-4E6D-9A1F-2C8D5E6F70xx}
#define NETPEN_MAKE_GUID(suffix) \
    { 0x7A3F0E21, 0x5B4C, 0x4E6D, { 0x9A, 0x1F, 0x2C, 0x8D, 0x5E, 0x6F, 0x70, (suffix) } }

static const GUID NETPEN_CALLOUT_KEYS[6] = {
    NETPEN_MAKE_GUID(NETPEN_GUID_SUFFIX_CONNECT_V4),
    NETPEN_MAKE_GUID(NETPEN_GUID_SUFFIX_CONNECT_V6),
    NETPEN_MAKE_GUID(NETPEN_GUID_SUFFIX_FLOW_V4),
    NETPEN_MAKE_GUID(NETPEN_GUID_SUFFIX_FLOW_V6),
    NETPEN_MAKE_GUID(NETPEN_GUID_SUFFIX_REDIRECT_V4),
    NETPEN_MAKE_GUID(NETPEN_GUID_SUFFIX_REDIRECT_V6),
};

typedef struct _NP_SOCKADDR_IN {
    USHORT sin_family;
    USHORT sin_port;
    ULONG sin_addr;
    UCHAR sin_zero[8];
} NP_SOCKADDR_IN;

typedef struct _NP_SOCKADDR_IN6 {
    USHORT sin6_family;
    USHORT sin6_port;
    ULONG sin6_flowinfo;
    UCHAR sin6_addr[16];
    ULONG sin6_scope_id;
} NP_SOCKADDR_IN6;

static USHORT NetPenHtons(USHORT v)
{
    return (USHORT)((v << 8) | (v >> 8));
}

static VOID NetPenPermit(_Inout_ FWPS_CLASSIFY_OUT0* out)
{
    out->actionType = FWP_ACTION_PERMIT;
    InterlockedIncrement64(&g_NetPen.permitted);
}

static VOID NetPenBlock(_Inout_ FWPS_CLASSIFY_OUT0* out)
{
    out->actionType = FWP_ACTION_BLOCK;
    out->rights &= ~FWPS_RIGHT_ACTION_WRITE;
    InterlockedIncrement64(&g_NetPen.blocked);
}

static NTSTATUS NTAPI NetPenNotify(
    _In_ FWPS_CALLOUT_NOTIFY_TYPE notifyType,
    _In_ const GUID* filterKey,
    _Inout_ const FWPS_FILTER1* filter)
{
    UNREFERENCED_PARAMETER(notifyType);
    UNREFERENCED_PARAMETER(filterKey);
    UNREFERENCED_PARAMETER(filter);
    return STATUS_SUCCESS;
}

static BOOLEAN NetPenIsLoopbackV4(ULONG addr)
{
    return (addr & 0x000000FFu) == 0x0000007Fu;   // 网络字节序 127.0.0.0/8
}

static BOOLEAN NetPenIsLoopbackV6(const FWP_BYTE_ARRAY16* a)
{
    UINT i;
    if (!a) return FALSE;
    for (i = 0; i < 15; ++i) if (a->byteArray16[i] != 0) return FALSE;
    if (a->byteArray16[15] == 1) return TRUE;
    // ::ffff:127.x.x.x
    for (i = 0; i < 10; ++i) if (a->byteArray16[i] != 0) return FALSE;
    return a->byteArray16[10] == 0xFF && a->byteArray16[11] == 0xFF && a->byteArray16[12] == 127;
}

// ---- 建连判定 ----
static VOID NTAPI NetPenClassifyConnect(
    _In_ const FWPS_INCOMING_VALUES0* inFixedValues,
    _In_ const FWPS_INCOMING_METADATA_VALUES0* inMetaValues,
    _Inout_opt_ void* layerData,
    _In_opt_ const void* classifyContext,
    _In_ const FWPS_FILTER1* filter,
    _In_ UINT64 flowContext,
    _Inout_ FWPS_CLASSIFY_OUT0* classifyOut)
{
    NETPEN_RULE rule;
    ULONG pid;
    BOOLEAN isV6;
    UINT8 proto;
    USHORT remotePort;
    UNREFERENCED_PARAMETER(layerData);
    UNREFERENCED_PARAMETER(classifyContext);
    UNREFERENCED_PARAMETER(filter);
    UNREFERENCED_PARAMETER(flowContext);

    if (!(inMetaValues->currentMetadataValues & FWPS_METADATA_FIELD_PROCESS_ID)) {
        NetPenPermit(classifyOut);
        return;
    }
    pid = (ULONG)inMetaValues->processId;
    if (!NetPenLookupPolicyByPid(pid, &rule)) {
        NetPenPermit(classifyOut);   // 无策略 = 默认直通；默认阻断由用户态 kill switch 负责
        return;
    }
    if (rule.action == NetPenActionBlock) {
        NetPenBlock(classifyOut);
        return;
    }
    isV6 = (inFixedValues->layerId == FWPS_LAYER_ALE_AUTH_CONNECT_V6);
    proto = isV6
        ? inFixedValues->incomingValue[FWPS_FIELD_ALE_AUTH_CONNECT_V6_IP_PROTOCOL].value.uint8
        : inFixedValues->incomingValue[FWPS_FIELD_ALE_AUTH_CONNECT_V4_IP_PROTOCOL].value.uint8;
    remotePort = isV6
        ? inFixedValues->incomingValue[FWPS_FIELD_ALE_AUTH_CONNECT_V6_IP_REMOTE_PORT].value.uint16
        : inFixedValues->incomingValue[FWPS_FIELD_ALE_AUTH_CONNECT_V4_IP_REMOTE_PORT].value.uint16;

    // WFP 模式下受保护进程的其他 UDP 直接丢弃；UDP 53 由重定向层转到内置 DNS。
    if (rule.action == NetPenActionProxy && g_NetPen.policy.redirect.enabled &&
        proto == IPPROTO_UDP && remotePort != 53) {
        InterlockedIncrement64(&g_NetPen.udpDropped);
        NetPenBlock(classifyOut);
        return;
    }
    NetPenPermit(classifyOut);       // Proxy：TCP/UDP53 在重定向层或 FLOW_ESTABLISHED 处理
}

// ---- 流建立：写流表（兼容旧模式） ----
static VOID NetPenFillKey(
    _In_ const FWPS_INCOMING_VALUES0* v, _In_ BOOLEAN isV6, _Out_ NETPEN_FLOW_KEY* key)
{
    RtlZeroMemory(key, sizeof(*key));
    key->isV6 = isV6;
    if (!isV6) {
        key->protocol = v->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_PROTOCOL].value.uint8;
        key->localAddr[0] = v->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_LOCAL_ADDRESS].value.uint32;
        key->remoteAddr[0] = v->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_REMOTE_ADDRESS].value.uint32;
        key->localPort = v->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_LOCAL_PORT].value.uint16;
        key->remotePort = v->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_REMOTE_PORT].value.uint16;
    } else {
        const FWP_BYTE_ARRAY16* la = v->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V6_IP_LOCAL_ADDRESS].value.byteArray16;
        const FWP_BYTE_ARRAY16* ra = v->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V6_IP_REMOTE_ADDRESS].value.byteArray16;
        key->protocol = v->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V6_IP_PROTOCOL].value.uint8;
        key->localPort = v->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V6_IP_LOCAL_PORT].value.uint16;
        key->remotePort = v->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V6_IP_REMOTE_PORT].value.uint16;
        if (la) RtlCopyMemory(key->localAddr, la->byteArray16, 16);
        if (ra) RtlCopyMemory(key->remoteAddr, ra->byteArray16, 16);
    }
}

static VOID NTAPI NetPenClassifyFlow(
    _In_ const FWPS_INCOMING_VALUES0* inFixedValues,
    _In_ const FWPS_INCOMING_METADATA_VALUES0* inMetaValues,
    _Inout_opt_ void* layerData,
    _In_opt_ const void* classifyContext,
    _In_ const FWPS_FILTER1* filter,
    _In_ UINT64 flowContext,
    _Inout_ FWPS_CLASSIFY_OUT0* classifyOut)
{
    NETPEN_RULE rule;
    NETPEN_FLOW_KEY key;
    NETPEN_FLOW_ENTRY* entry = NULL;
    ULONG pid;
    BOOLEAN isV6;
    UINT16 layerId;
    UINT32 calloutId;
    UINT8 proto;
    UNREFERENCED_PARAMETER(layerData);
    UNREFERENCED_PARAMETER(classifyContext);
    UNREFERENCED_PARAMETER(flowContext);

    classifyOut->actionType = FWP_ACTION_PERMIT;
    if (!(inMetaValues->currentMetadataValues & FWPS_METADATA_FIELD_PROCESS_ID)) return;
    pid = (ULONG)inMetaValues->processId;
    if (!NetPenLookupPolicyByPid(pid, &rule)) return;
    if (rule.action != NetPenActionProxy) return;

    isV6 = (inFixedValues->layerId == FWPS_LAYER_ALE_FLOW_ESTABLISHED_V6);
    proto = isV6
        ? inFixedValues->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V6_IP_PROTOCOL].value.uint8
        : inFixedValues->incomingValue[FWPS_FIELD_ALE_FLOW_ESTABLISHED_V4_IP_PROTOCOL].value.uint8;
    // 重定向模式下仅对 TCP 打兼容标签，UDP 不进入旧包级转发器。
    if (g_NetPen.policy.redirect.enabled && proto != IPPROTO_TCP) return;

    layerId = inFixedValues->layerId;
    calloutId = isV6 ? g_NetPen.calloutIds[3] : g_NetPen.calloutIds[2];

    NetPenFillKey(inFixedValues, isV6, &key);
    if (!NT_SUCCESS(NetPenFlowInsert(&key, &rule, pid, &entry))) return;

    // 关联 flow context，流销毁时 WFP 回调 NetPenFlowDelete 释放条目。
    if (inMetaValues->currentMetadataValues & FWPS_METADATA_FIELD_FLOW_HANDLE) {
        NTSTATUS status = FwpsFlowAssociateContext0(
            inMetaValues->flowHandle, layerId, calloutId, (UINT64)(ULONG_PTR)entry);
        if (NT_SUCCESS(status)) {
            InterlockedIncrement64(&g_NetPen.tagged);
            return;
        }
    }
    // 无法关联则立即回收，避免条目泄漏；这条流本轮不代理。
    NetPenFlowRemove((UINT64)(ULONG_PTR)entry);
}

// ---- 连接重定向 ----
static VOID NTAPI NetPenClassifyConnectRedirect(
    _In_ const FWPS_INCOMING_VALUES0* inFixedValues,
    _In_ const FWPS_INCOMING_METADATA_VALUES0* inMetaValues,
    _Inout_opt_ void* layerData,
    _In_opt_ const void* classifyContext,
    _In_ const FWPS_FILTER1* filter,
    _In_ UINT64 flowContext,
    _Inout_ FWPS_CLASSIFY_OUT0* classifyOut)
{
    NETPEN_RULE rule;
    NETPEN_REDIRECT_CONFIG cfg;
    ULONG pid;
    BOOLEAN isV6;
    UINT8 proto;
    USHORT remotePort;
    USHORT targetPort;
    BOOLEAN loopback = FALSE;
    UINT64 classifyHandle = 0;
    FWPS_CONNECT_REQUEST0* req = NULL;
    NTSTATUS status;
    UNREFERENCED_PARAMETER(layerData);
    UNREFERENCED_PARAMETER(flowContext);

    if (!(classifyOut->rights & FWPS_RIGHT_ACTION_WRITE)) return;
    if (!(inMetaValues->currentMetadataValues & FWPS_METADATA_FIELD_PROCESS_ID)) {
        NetPenPermit(classifyOut);
        return;
    }
    if (!NetPenGetRedirectConfig(&cfg)) {
        NetPenPermit(classifyOut);
        return;
    }
    pid = (ULONG)inMetaValues->processId;
    if (pid == cfg.relayPid) {
        NetPenPermit(classifyOut);
        return;
    }
    if (!NetPenLookupPolicyByPid(pid, &rule)) {
        NetPenPermit(classifyOut);
        return;
    }
    if (rule.action == NetPenActionBlock) {
        NetPenBlock(classifyOut);
        return;
    }
    if (rule.action != NetPenActionProxy) {
        NetPenPermit(classifyOut);
        return;
    }

    isV6 = (inFixedValues->layerId == FWPS_LAYER_ALE_CONNECT_REDIRECT_V6);
    if (!isV6) {
        proto = inFixedValues->incomingValue[FWPS_FIELD_ALE_CONNECT_REDIRECT_V4_IP_PROTOCOL].value.uint8;
        remotePort = inFixedValues->incomingValue[FWPS_FIELD_ALE_CONNECT_REDIRECT_V4_IP_REMOTE_PORT].value.uint16;
        loopback = NetPenIsLoopbackV4(
            inFixedValues->incomingValue[FWPS_FIELD_ALE_CONNECT_REDIRECT_V4_IP_REMOTE_ADDRESS].value.uint32);
    } else {
        proto = inFixedValues->incomingValue[FWPS_FIELD_ALE_CONNECT_REDIRECT_V6_IP_PROTOCOL].value.uint8;
        remotePort = inFixedValues->incomingValue[FWPS_FIELD_ALE_CONNECT_REDIRECT_V6_IP_REMOTE_PORT].value.uint16;
        loopback = NetPenIsLoopbackV6(
            inFixedValues->incomingValue[FWPS_FIELD_ALE_CONNECT_REDIRECT_V6_IP_REMOTE_ADDRESS].value.byteArray16);
    }
    if (loopback) {
        NetPenPermit(classifyOut);    // 回环流量不劫持，避免自环
        return;
    }

    if (proto == IPPROTO_TCP) {
        targetPort = cfg.tcpPort;
    } else if (proto == IPPROTO_UDP) {
        if (remotePort != 53) {
            InterlockedIncrement64(&g_NetPen.udpDropped);
            NetPenBlock(classifyOut);
            return;
        }
        targetPort = cfg.dnsPort;
        if (targetPort == 0) {
            InterlockedIncrement64(&g_NetPen.udpDropped);
            NetPenBlock(classifyOut);
            return;
        }
    } else {
        NetPenPermit(classifyOut);
        return;
    }
    if (targetPort == 0 || cfg.relayPid == 0 || !g_NetPen.redirectHandle) {
        NetPenBlock(classifyOut);     // 重定向配置不完整时 fail-closed
        return;
    }

    // 已经被本驱动或其他 callout 重定向过的连接不再重复改写。
    if (inMetaValues->currentMetadataValues & FWPS_METADATA_FIELD_REDIRECT_RECORD_HANDLE) {
        FWPS_CONNECTION_REDIRECT_STATE st = FwpsQueryConnectionRedirectState0(
            inMetaValues->redirectRecords, g_NetPen.redirectHandle, NULL);
        if (st == FWPS_CONNECTION_REDIRECTED_BY_SELF ||
            st == FWPS_CONNECTION_REDIRECTED_BY_OTHER ||
            st == FWPS_CONNECTION_PREVIOUSLY_REDIRECTED_BY_SELF) {
            NetPenPermit(classifyOut);
            return;
        }
    }

    if (!classifyContext) {
        NetPenBlock(classifyOut);
        return;
    }
    status = FwpsAcquireClassifyHandle0((void*)classifyContext, 0, &classifyHandle);
    if (!NT_SUCCESS(status)) {
        NetPenBlock(classifyOut);
        return;
    }
    status = FwpsAcquireWritableLayerDataPointer0(
        classifyHandle, filter->filterId, 0, (PVOID*)&req, classifyOut);
    if (!NT_SUCCESS(status) || !req) {
        FwpsReleaseClassifyHandle0(classifyHandle);
        NetPenBlock(classifyOut);
        return;
    }

    if (req->localRedirectHandle || req->previousVersion) {
        FwpsApplyModifiedLayerData0(classifyHandle, req, 0);
        FwpsReleaseClassifyHandle0(classifyHandle);
        NetPenPermit(classifyOut);   // 已由其他重定向器处理，避免冲突
        return;
    }

    RtlZeroMemory(&req->remoteAddressAndPort, sizeof(req->remoteAddressAndPort));
    if (!isV6) {
        NP_SOCKADDR_IN* sin = (NP_SOCKADDR_IN*)&req->remoteAddressAndPort;
        sin->sin_family = 2;          // AF_INET
        sin->sin_port = NetPenHtons(targetPort);
        sin->sin_addr = RtlUlongByteSwap(0x7F000001u);
    } else {
        NP_SOCKADDR_IN6* sin6 = (NP_SOCKADDR_IN6*)&req->remoteAddressAndPort;
        sin6->sin6_family = 23;       // AF_INET6
        sin6->sin6_port = NetPenHtons(targetPort);
        sin6->sin6_addr[15] = 1;      // ::1
    }
    req->localRedirectTargetPID = cfg.relayPid;
    req->localRedirectHandle = g_NetPen.redirectHandle;
    req->localRedirectContext = NULL;
    req->localRedirectContextSize = 0;

    FwpsApplyModifiedLayerData0(classifyHandle, req, 0);
    FwpsReleaseClassifyHandle0(classifyHandle);

    if (proto == IPPROTO_UDP)
        InterlockedIncrement64(&g_NetPen.redirectedDns);
    else
        InterlockedIncrement64(&g_NetPen.redirectedTcp);
    NetPenPermit(classifyOut);
}

static VOID NTAPI NetPenFlowDelete(
    _In_ UINT16 layerId, _In_ UINT32 calloutId, _In_ UINT64 flowContext)
{
    UNREFERENCED_PARAMETER(layerId);
    UNREFERENCED_PARAMETER(calloutId);
    NetPenFlowRemove(flowContext);
}

NTSTATUS NetPenRegisterCallouts(_In_ PDEVICE_OBJECT deviceObject)
{
    NTSTATUS status = STATUS_SUCCESS;
    ULONG i;
    GUID providerGuid = NETPEN_MAKE_GUID(NETPEN_GUID_SUFFIX_PROVIDER);

    status = FwpsRedirectHandleCreate0(&providerGuid, 0, &g_NetPen.redirectHandle);
    if (!NT_SUCCESS(status)) return status;

    for (i = 0; i < 6; ++i) {
        FWPS_CALLOUT1 callout;
        RtlZeroMemory(&callout, sizeof(callout));
        callout.calloutKey = NETPEN_CALLOUT_KEYS[i];
        if (i < 2) callout.classifyFn = NetPenClassifyConnect;
        else if (i < 4) {
            callout.classifyFn = NetPenClassifyFlow;
            callout.flowDeleteFn = NetPenFlowDelete;
        } else {
            callout.classifyFn = NetPenClassifyConnectRedirect;
        }
        callout.notifyFn = NetPenNotify;
        status = FwpsCalloutRegister1(deviceObject, &callout, &g_NetPen.calloutIds[i]);
        if (!NT_SUCCESS(status)) {
            NetPenUnregisterCallouts();
            return status;
        }
        g_NetPen.calloutsRegistered[i] = TRUE;
    }
    return status;
}

VOID NetPenUnregisterCallouts(VOID)
{
    ULONG i;
    for (i = 0; i < 6; ++i) {
        if (g_NetPen.calloutsRegistered[i]) {
            FwpsCalloutUnregisterById0(g_NetPen.calloutIds[i]);
            g_NetPen.calloutsRegistered[i] = FALSE;
        }
    }
    if (g_NetPen.redirectHandle) {
        FwpsRedirectHandleDestroy0(g_NetPen.redirectHandle);
        g_NetPen.redirectHandle = NULL;
    }
}