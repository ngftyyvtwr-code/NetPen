// NetPenCtl — 用户态控制程序（骨架）。
// 职责：注册 WFP provider/sublayer/callout/filter，向驱动下发策略，查询流表与统计。
// 后续拆成常驻服务 + GUI；包级转发器（WinDivert/WinpkFilter）复用本文件的 lookup 逻辑。
// winsock2.h 必须先于 windows.h，否则旧版 winsock.h 与 fwpmu.h 引入的 ws2def.h 冲突。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#include <initguid.h>
#include <fwpmu.h>
#include <ws2tcpip.h>
#include <stdio.h>
#include <wchar.h>

#include "NetPenIoctl.h"

#pragma comment(lib, "fwpuclnt.lib")
#pragma comment(lib, "ws2_32.lib")

static GUID MakeGuid(UCHAR suffix)
{
    GUID g = { 0x7A3F0E21, 0x5B4C, 0x4E6D, { 0x9A, 0x1F, 0x2C, 0x8D, 0x5E, 0x6F, 0x70, suffix } };
    return g;
}

static const GUID* kLayers[6] = {
    &FWPM_LAYER_ALE_AUTH_CONNECT_V4,
    &FWPM_LAYER_ALE_AUTH_CONNECT_V6,
    &FWPM_LAYER_ALE_FLOW_ESTABLISHED_V4,
    &FWPM_LAYER_ALE_FLOW_ESTABLISHED_V6,
    &FWPM_LAYER_ALE_CONNECT_REDIRECT_V4,
    &FWPM_LAYER_ALE_CONNECT_REDIRECT_V6,
};
static const UCHAR kCalloutSuffix[6] = {
    NETPEN_GUID_SUFFIX_CONNECT_V4, NETPEN_GUID_SUFFIX_CONNECT_V6,
    NETPEN_GUID_SUFFIX_FLOW_V4, NETPEN_GUID_SUFFIX_FLOW_V6,
    NETPEN_GUID_SUFFIX_REDIRECT_V4, NETPEN_GUID_SUFFIX_REDIRECT_V6
};
static const UCHAR kFilterSuffix[6] = { 0x20, 0x21, 0x22, 0x23, 0x24, 0x25 };
static const wchar_t* kCalloutName[6] = {
    L"NetPen Connect V4", L"NetPen Connect V6",
    L"NetPen FlowTag V4", L"NetPen FlowTag V6",
    L"NetPen Redirect V4", L"NetPen Redirect V6"
};
static const wchar_t* kFilterName[6] = {
    L"NetPen Connect Filter V4", L"NetPen Connect Filter V6",
    L"NetPen FlowTag Filter V4", L"NetPen FlowTag Filter V6",
    L"NetPen Redirect Filter V4", L"NetPen Redirect Filter V6"
};

static HANDLE OpenDriver()
{
    return CreateFileW(NETPEN_USER_PATH, GENERIC_READ | GENERIC_WRITE,
                       0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
}

static DWORD InstallWfpObjects()
{
    HANDLE engine = NULL;
    FWPM_SESSION0 session = { 0 };
    DWORD err;
    int i;

    // 普通会话（flags=0）：WFP 对象在控制进程退出后仍保留，直到 clean 删除或重启；
    // 这样 install / policy / stats 可以作为独立命令分步执行。
    // 注意：不要用 FWPM_SESSION_FLAG_DYNAMIC，否则 install 进程一退出过滤器就被回收。
    session.flags = 0;
    err = FwpmEngineOpen0(NULL, RPC_C_AUTHN_WINNT, NULL, &session, &engine);
    if (err != ERROR_SUCCESS) return err;

    GUID providerKey = MakeGuid(NETPEN_GUID_SUFFIX_PROVIDER);
    GUID sublayerKey = MakeGuid(NETPEN_GUID_SUFFIX_SUBLAYER);

    FWPM_PROVIDER0 provider = { 0 };
    provider.providerKey = providerKey;
    provider.displayData.name = (wchar_t*)L"NetPen";
    provider.displayData.description = (wchar_t*)L"NetPen per-process network isolation";
    FwpmProviderAdd0(engine, &provider, NULL);   // 已存在则忽略

    FWPM_SUBLAYER0 sublayer = { 0 };
    sublayer.subLayerKey = sublayerKey;
    sublayer.displayData.name = (wchar_t*)L"NetPen";
    sublayer.providerKey = &providerKey;
    sublayer.weight = 0x100;
    FwpmSubLayerAdd0(engine, &sublayer, NULL);

    for (i = 0; i < 6; ++i) {
        GUID calloutKey = MakeGuid(kCalloutSuffix[i]);
        FWPM_CALLOUT0 callout = { 0 };
        callout.calloutKey = calloutKey;
        callout.displayData.name = (wchar_t*)kCalloutName[i];
        callout.providerKey = &providerKey;
        callout.applicableLayer = *kLayers[i];
        err = FwpmCalloutAdd0(engine, &callout, NULL, NULL);
        if (err != ERROR_SUCCESS && err != FWP_E_ALREADY_EXISTS) {
            wprintf(L"FwpmCalloutAdd0[%d] failed: %lu（驱动未运行时会返回此错误）\n", i, err);
        }

        FWPM_FILTER0 filter = { 0 };
        filter.filterKey = MakeGuid(kFilterSuffix[i]);
        filter.displayData.name = (wchar_t*)kFilterName[i];
        filter.layerKey = *kLayers[i];
        filter.subLayerKey = sublayerKey;
        filter.providerKey = &providerKey;
        filter.weight.type = FWP_UINT8;
        filter.weight.uint8 = 15;
        filter.action.type = FWP_ACTION_CALLOUT_UNKNOWN;
        filter.action.calloutKey = calloutKey;
        err = FwpmFilterAdd0(engine, &filter, NULL, NULL);
        if (err != ERROR_SUCCESS && err != FWP_E_ALREADY_EXISTS)
            wprintf(L"FwpmFilterAdd0[%d] failed: %lu\n", i, err);
    }

    FwpmEngineClose0(engine);
    return ERROR_SUCCESS;
}

static DWORD RemoveWfpObjects()
{
    HANDLE engine = NULL;
    FWPM_SESSION0 session = { 0 };
    DWORD err = FwpmEngineOpen0(NULL, RPC_C_AUTHN_WINNT, NULL, &session, &engine);
    if (err != ERROR_SUCCESS) return err;
    int i;
    for (i = 0; i < 6; ++i) {
        GUID f = MakeGuid(kFilterSuffix[i]);
        GUID c = MakeGuid(kCalloutSuffix[i]);
        FwpmFilterDeleteByKey0(engine, &f);
        FwpmCalloutDeleteByKey0(engine, &c);
    }
    GUID s = MakeGuid(NETPEN_GUID_SUFFIX_SUBLAYER);
    GUID p = MakeGuid(NETPEN_GUID_SUFFIX_PROVIDER);
    FwpmSubLayerDeleteByKey0(engine, &s);
    FwpmProviderDeleteByKey0(engine, &p);
    FwpmEngineClose0(engine);
    return ERROR_SUCCESS;
}

static void PrintStats(HANDLE dev)
{
    NETPEN_STATS stats;
    DWORD bytes = 0;
    if (!DeviceIoControl(dev, NETPEN_IOCTL_GET_STATS, NULL, 0, &stats, sizeof(stats), &bytes, NULL)) {
        wprintf(L"GET_STATS failed: %lu\n", GetLastError());
        return;
    }
    wprintf(L"policyVersion=%u rules=%u trackedPids=%u flows=%u\n",
            stats.policyVersion, stats.ruleCount, stats.processCount, stats.flowCount);
    wprintf(L"permitted=%llu blocked=%llu tagged=%llu redirectedTcp=%llu redirectedDns=%llu udpDropped=%llu\n",
            (unsigned long long)stats.permitted,
            (unsigned long long)stats.blocked,
            (unsigned long long)stats.tagged,
            (unsigned long long)stats.redirectedTcp,
            (unsigned long long)stats.redirectedDns,
            (unsigned long long)stats.udpDropped);
}

int wmain(int argc, wchar_t** argv)
{
    if (argc < 2) {
        wprintf(L"NetPenCtl <command>\n"
                L"  install                          注册 WFP 对象（需驱动已启动、管理员）\n"
                L"  policy <exe> <proxy|direct|block> [proxyPort]  下发单条策略\n"
                L"  lookup <tcp|udp> <localIp> <localPort> <remoteIp> <remotePort>  查流表\n"
                L"  process <pid>                    按 PID 查策略与进程树根\n"
                L"  redirect <relayPid> <tcpPort> <dnsPort>  启用 WFP 重定向\n"
                L"  stats                            查看驱动统计\n"
                L"  clean                            删除 WFP 对象并清空策略\n");
        return 1;
    }

    if (!_wcsicmp(argv[1], L"install")) {
        DWORD err = InstallWfpObjects();
        wprintf(err == ERROR_SUCCESS ? L"WFP 对象已注册\n" : L"install failed: %lu\n", err);
        return err == ERROR_SUCCESS ? 0 : 1;
    }
    if (!_wcsicmp(argv[1], L"clean")) {
        HANDLE dev = OpenDriver();
        if (dev != INVALID_HANDLE_VALUE) {
            DeviceIoControl(dev, NETPEN_IOCTL_CLEAR_POLICY, NULL, 0, NULL, 0, NULL, NULL);
            CloseHandle(dev);
        }
        RemoveWfpObjects();
        wprintf(L"已清理\n");
        return 0;
    }

    HANDLE dev = OpenDriver();
    if (dev == INVALID_HANDLE_VALUE) {
        wprintf(L"打开 \\\\.\\NetPen 失败: %lu（驱动未启动？）\n", GetLastError());
        return 1;
    }

    int rc = 0;
    if (!_wcsicmp(argv[1], L"policy") && argc >= 4) {
        NETPEN_POLICY policy;
        ZeroMemory(&policy, sizeof(policy));
        policy.version = NETPEN_PROTOCOL_VERSION;
        policy.policyVersion = 1;
        policy.ruleCount = 1;
        NETPEN_RULE& r = policy.rules[0];
        r.policyId = 1;
        r.action = !_wcsicmp(argv[3], L"proxy") ? NetPenActionProxy
                 : !_wcsicmp(argv[3], L"block") ? NetPenActionBlock : NetPenActionDirect;
        r.proxyPort = (argc >= 5) ? (NP_U16)_wtoi(argv[4]) : 1080;
        wcsncpy_s(r.imageName, argv[2], _TRUNCATE);
        DWORD bytes = 0;
        if (!DeviceIoControl(dev, NETPEN_IOCTL_SET_POLICY, &policy, sizeof(policy), NULL, 0, &bytes, NULL)) {
            wprintf(L"SET_POLICY failed: %lu\n", GetLastError());
            rc = 1;
        } else {
            wprintf(L"策略已下发: %s -> %s (relay 端口 %u)\n", argv[2], argv[3], r.proxyPort);
            PrintStats(dev);
        }
    } else if (!_wcsicmp(argv[1], L"lookup") && argc >= 7) {
        NETPEN_LOOKUP_REQUEST req;
        NETPEN_FLOW_INFO info;
        ZeroMemory(&req, sizeof(req));
        req.key.protocol = !_wcsicmp(argv[2], L"tcp") ? IPPROTO_TCP : IPPROTO_UDP;
        req.key.localPort = (NP_U16)_wtoi(argv[4]);
        req.key.remotePort = (NP_U16)_wtoi(argv[6]);
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
        char la[64], ra[64];
        WideCharToMultiByte(CP_ACP, 0, argv[3], -1, la, 64, NULL, NULL);
        WideCharToMultiByte(CP_ACP, 0, argv[5], -1, ra, 64, NULL, NULL);
        if (inet_pton(AF_INET, la, &req.key.localAddr[0]) != 1 ||
            inet_pton(AF_INET, ra, &req.key.remoteAddr[0]) != 1) {
            wprintf(L"目前 lookup 示例只支持 IPv4 字面量\n");
            CloseHandle(dev);
            return 1;
        }
        DWORD bytes = 0;
        if (!DeviceIoControl(dev, NETPEN_IOCTL_LOOKUP_FLOW, &req, sizeof(req), &info, sizeof(info), &bytes, NULL)) {
            wprintf(L"未命中（或查询失败）: %lu\n", GetLastError());
            rc = 1;
        } else {
            wprintf(L"命中: policyId=%u action=%u proxyPort=%u pid=%u policyVersion=%u\n",
                    info.policyId, info.action, info.proxyPort, info.pid, info.policyVersion);
        }
        WSACleanup();
    } else if (!_wcsicmp(argv[1], L"process") && argc >= 3) {
        NETPEN_PROCESS_QUERY q = { 0 };
        NETPEN_PROCESS_INFO info;
        DWORD bytes = 0;
        q.pid = (NP_U32)_wtoi(argv[2]);
        if (!DeviceIoControl(dev, NETPEN_IOCTL_LOOKUP_PROCESS, &q, sizeof(q), &info, sizeof(info), &bytes, NULL)) {
            wprintf(L"未找到进程策略: %lu\n", GetLastError());
            rc = 1;
        } else {
            wprintf(L"pid=%u action=%u policyId=%u sessionRoot=%u image=%ls sessionImage=%ls\n",
                    q.pid, info.action, info.policyId, info.sessionRoot,
                    info.imageName, info.sessionImage);
        }
    } else if (!_wcsicmp(argv[1], L"redirect") && argc >= 5) {
        NETPEN_REDIRECT_CONFIG cfg = { 0 };
        DWORD bytes = 0;
        cfg.enabled = 1;
        cfg.relayPid = (NP_U32)_wtoi(argv[2]);
        cfg.tcpPort = (NP_U16)_wtoi(argv[3]);
        cfg.dnsPort = (NP_U16)_wtoi(argv[4]);
        if (!DeviceIoControl(dev, NETPEN_IOCTL_SET_REDIRECT, &cfg, sizeof(cfg), NULL, 0, &bytes, NULL)) {
            wprintf(L"SET_REDIRECT failed: %lu\n", GetLastError());
            rc = 1;
        } else {
            wprintf(L"重定向已启用: relayPid=%u tcpPort=%u dnsPort=%u\n", cfg.relayPid, cfg.tcpPort, cfg.dnsPort);
        }
    } else if (!_wcsicmp(argv[1], L"stats")) {
        PrintStats(dev);
    } else {
        wprintf(L"未知命令或参数不足\n");
        rc = 1;
    }

    CloseHandle(dev);
    return rc;
}
