// NetPen.h — 驱动内部公共声明（协议 v2：WFP 重定向 + 内核进程树）。
#pragma once

// fwpsk.h 使用 NET_BUFFER_LIST，需要 ndis.h 提供 NDIS6 声明（默认只给旧式声明）。
#ifndef NDIS60
#define NDIS60 1
#endif

#include <ntddk.h>
#include <ndis.h>
#include <wdf.h>
#include <fwpsk.h>
#include <fwpmtypes.h>

#include "NetPenIoctl.h"

#define NETPEN_TAG              'nPeN'
#define NETPEN_FLOW_MAGIC       0x4E50464Cu  // 'NPF L'
#define NETPEN_PROC_HASH_BUCKETS 256
#define NETPEN_FLOW_BUCKETS      256
#define NETPEN_MAX_TRACKED_PROCESSES 1024
#define NETPEN_MAX_FLOWS         2048
#define NETPEN_PROC_FLAG_EXITED  0x0001u

// 内核进程树节点：保留 EPROCESS 引用到进程退出；退出后保留元数据用于父进程退出后的
// 继承/审计（只释放对象引用，记录本身延迟回收，PID 复用时才替换）。
typedef struct _NETPEN_PROCESS_ENTRY {
    LIST_ENTRY HashLink;
    HANDLE Pid;
    ULONG ParentPid;
    ULONG PolicyId;
    ULONG SessionRoot;
    ULONG Flags;
    LONGLONG CreateTime;
    PEPROCESS Process;
    WCHAR ImagePath[NETPEN_MAX_IMAGE_PATH];
    WCHAR ImageBase[NETPEN_MAX_IMAGE_NAME];
    WCHAR CmdLine[NETPEN_MAX_CMDLINE_MATCH];
} NETPEN_PROCESS_ENTRY;

// 五元组 -> 策略。生命周期由 flowDeleteFn 管理。
typedef struct _NETPEN_FLOW_ENTRY {
    LIST_ENTRY Link;
    ULONG Magic;                 // NETPEN_FLOW_MAGIC
    NETPEN_FLOW_INFO Info;
    LARGE_INTEGER LastTick;
} NETPEN_FLOW_ENTRY;

typedef struct _NETPEN_CONTEXT {
    WDFDEVICE device;
    PDEVICE_OBJECT wdmDevice;

    KSPIN_LOCK lock;             // 保护规则/进程表/流表
    NETPEN_POLICY policy;        // 当前策略
    LIST_ENTRY processHash[NETPEN_PROC_HASH_BUCKETS];
    LIST_ENTRY flows[NETPEN_FLOW_BUCKETS];
    ULONG processCount;
    ULONG flowCount;

    NPAGED_LOOKASIDE_LIST ProcessLookaside;
    NPAGED_LOOKASIDE_LIST FlowLookaside;
    BOOLEAN ProcessLookasideReady;
    BOOLEAN FlowLookasideReady;

    UINT32 calloutIds[6];        // connect v4/v6, flow v4/v6, redirect v4/v6
    BOOLEAN calloutsRegistered[6];
    HANDLE redirectHandle;       // FwpsRedirectHandleCreate0
    BOOLEAN processNotifyActive;

    volatile LONG64 permitted;
    volatile LONG64 blocked;
    volatile LONG64 tagged;
    volatile LONG64 redirectedTcp;
    volatile LONG64 redirectedDns;
    volatile LONG64 udpDropped;
} NETPEN_CONTEXT;

extern NETPEN_CONTEXT g_NetPen;

// ---- State.c ----
VOID NetPenStateInit(VOID);
VOID NetPenStateCleanup(VOID);
NTSTATUS NetPenSetPolicy(_In_ const NETPEN_POLICY* policy);
VOID NetPenClearPolicy(VOID);
NTSTATUS NetPenBindProcess(_In_ ULONG pid, _In_ ULONG policyId);
BOOLEAN NetPenLookupPolicyByPid(_In_ ULONG pid, _Out_ NETPEN_RULE* rule);
VOID NetPenProcessNotify(_In_opt_ PEPROCESS process, _In_ ULONG pid, _In_ ULONG parentPid,
                         _In_opt_ PCUNICODE_STRING imageName, _In_opt_ PCUNICODE_STRING cmdLine,
                         _In_ BOOLEAN create);
NTSTATUS NetPenSetRedirect(_In_ const NETPEN_REDIRECT_CONFIG* config);
BOOLEAN NetPenGetRedirectConfig(_Out_ NETPEN_REDIRECT_CONFIG* config);
NTSTATUS NetPenFlowInsert(_In_ const NETPEN_FLOW_KEY* key, _In_ const NETPEN_RULE* rule,
                          _In_ ULONG pid, _Out_ NETPEN_FLOW_ENTRY** entry);
VOID NetPenFlowRemove(_In_ UINT64 flowContext);
NTSTATUS NetPenFlowLookup(_In_ const NETPEN_FLOW_KEY* key, _Out_ NETPEN_FLOW_INFO* info);
NTSTATUS NetPenLookupProcess(_In_ ULONG pid, _Out_ NETPEN_PROCESS_INFO* info);
VOID NetPenGetStats(_Out_ NETPEN_STATS* stats);

// ---- Callout.c ----
NTSTATUS NetPenRegisterCallouts(_In_ PDEVICE_OBJECT deviceObject);
VOID NetPenUnregisterCallouts(VOID);

// ---- DriverEntry.c ----
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL NetPenEvtIoDeviceControl;
EVT_WDF_DRIVER_UNLOAD NetPenEvtDriverUnload;