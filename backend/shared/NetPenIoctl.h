// NetPenIoctl.h — 驱动与用户态共享的协议定义（协议 v2）。
// 同时被内核驱动(.c)和用户态服务(.cpp)包含，因此只用 C 兼容写法。
#pragma once

#ifdef _KERNEL_MODE
#include <ntddk.h>
typedef UINT8  NP_U8;
typedef UINT16 NP_U16;
typedef UINT32 NP_U32;
typedef UINT64 NP_U64;
typedef INT64  NP_I64;
#else
#include <windows.h>
#include <winioctl.h>
typedef UINT8  NP_U8;
typedef UINT16 NP_U16;
typedef UINT32 NP_U32;
typedef UINT64 NP_U64;
typedef INT64  NP_I64;
#endif

#define NETPEN_DEVICE_NAME   L"\\Device\\NetPen"
#define NETPEN_DOS_NAME      L"\\DosDevices\\NetPen"
#define NETPEN_USER_PATH     L"\\\\.\\NetPen"

// 协议版本：驱动与服务不一致时拒绝下发策略，避免结构错位。
// v2：增加完整路径/命令行匹配、内核进程树 sessionRoot、WFP 重定向配置。
#define NETPEN_PROTOCOL_VERSION 2u

#define NETPEN_MAX_IMAGE_NAME 64   // 进程映像文件名，如 "chrome.exe"（不含路径）
#define NETPEN_MAX_IMAGE_PATH 260  // 完整映像路径（UTF-16 字符数）
#define NETPEN_MAX_CMDLINE_MATCH 128
#define NETPEN_MAX_RULES      64

// 策略动作
typedef enum _NETPEN_ACTION {
    NetPenActionDirect = 0,  // 放行，不打标签
    NetPenActionBlock  = 1,  // 建连即阻断
    NetPenActionProxy  = 2,  // 放行并重定向给本地 relay（或旧模式打标签）
} NETPEN_ACTION;

// NETPEN_RULE.flags
#define NETPEN_RULE_FLAG_FULL_PATH 0x0001u  // imagePath 生效，按完整路径匹配
#define NETPEN_RULE_FLAG_CMDLINE   0x0002u  // cmdlineMatch 生效，按命令行子串匹配

// 一条策略：按映像名/完整路径/命令行匹配；子进程继承父进程策略。
typedef struct _NETPEN_RULE {
    NP_U32 policyId;
    NP_U32 action;                       // NETPEN_ACTION
    NP_U16 proxyPort;                    // 旧模式：本地 relay 监听端口；v2 WFP 模式由 redirect 全局端口决定
    NP_U16 flags;                        // NETPEN_RULE_FLAG_*
    wchar_t imageName[NETPEN_MAX_IMAGE_NAME];
    wchar_t imagePath[NETPEN_MAX_IMAGE_PATH];
    wchar_t cmdlineMatch[NETPEN_MAX_CMDLINE_MATCH];
} NETPEN_RULE;

// WFP 本地重定向配置：命中 Proxy 的 TCP 重定向到 127.0.0.1:tcpPort；
// 命中 Proxy 的 UDP 53 重定向到 127.0.0.1:dnsPort；其他 UDP 丢弃。
typedef struct _NETPEN_REDIRECT_CONFIG {
    NP_U32 enabled;                      // 0/1
    NP_U32 relayPid;                     // 接收重定向连接的 relay 进程 PID（本地重定向必需）
    NP_U16 tcpPort;                      // 主机字节序
    NP_U16 dnsPort;                      // 主机字节序，0 = 未启用 DNS 重定向
    NP_U32 reserved;
} NETPEN_REDIRECT_CONFIG;

typedef struct _NETPEN_POLICY {
    NP_U32 version;                      // NETPEN_PROTOCOL_VERSION
    NP_U32 policyVersion;                // 每次下发 +1，驱动与包级层据此对齐
    NP_U32 ruleCount;
    NP_U32 reserved;
    NETPEN_REDIRECT_CONFIG redirect;
    NETPEN_RULE rules[NETPEN_MAX_RULES];
} NETPEN_POLICY;

// 显式绑定某个 PID（用于服务启动时接管已在运行的进程）。
typedef struct _NETPEN_BIND_PROCESS {
    NP_U32 pid;
    NP_U32 policyId;
} NETPEN_BIND_PROCESS;

// 流表键：FLOW_ESTABLISHED 阶段记录，端口已确定，包级层可直接按五元组查询。
typedef struct _NETPEN_FLOW_KEY {
    NP_U8  isV6;
    NP_U8  protocol;                     // IPPROTO_TCP / IPPROTO_UDP
    NP_U16 localPort;                    // 主机字节序
    NP_U16 remotePort;                   // 主机字节序
    NP_U8  reserved[3];
    NP_U32 localAddr[4];                 // IPv4 只用 [0]，网络字节序
    NP_U32 remoteAddr[4];
} NETPEN_FLOW_KEY;

typedef struct _NETPEN_FLOW_INFO {
    NETPEN_FLOW_KEY key;
    NP_U32 policyId;
    NP_U32 action;
    NP_U16 proxyPort;
    NP_U16 reserved;
    NP_U32 pid;
    NP_U32 policyVersion;
} NETPEN_FLOW_INFO;

typedef struct _NETPEN_LOOKUP_REQUEST {
    NETPEN_FLOW_KEY key;
} NETPEN_LOOKUP_REQUEST;

// 按 PID 查策略：包级转发器在 TCP 建连（SYN）时流表尚无条目，
// 先用 GetExtendedTcpTable 拿到 PID，再经此 IOCTL 取该进程的规则。
typedef struct _NETPEN_PROCESS_QUERY {
    NP_U32 pid;
    NP_U32 reserved;
} NETPEN_PROCESS_QUERY;

typedef struct _NETPEN_PROCESS_INFO {
    NP_U32 policyId;
    NP_U32 action;
    NP_U16 proxyPort;
    NP_U16 reserved;
    NP_U32 policyVersion;
    NP_U32 sessionRoot;                  // 受保护进程树的根 PID（自身为根时为自身 PID）
    NP_U32 processFlags;                 // 0=活动；1=已退出但保留记录
    wchar_t imageName[NETPEN_MAX_IMAGE_NAME];
    wchar_t sessionImage[NETPEN_MAX_IMAGE_NAME];
} NETPEN_PROCESS_INFO;

typedef struct _NETPEN_STATS {
    NP_U32 policyVersion;
    NP_U32 ruleCount;
    NP_U32 processCount;                 // 被跟踪且有策略的 PID 数（含退出保留记录）
    NP_U32 flowCount;
    NP_U64 permitted;
    NP_U64 blocked;
    NP_U64 tagged;
    NP_U64 redirectedTcp;
    NP_U64 redirectedDns;
    NP_U64 udpDropped;
} NETPEN_STATS;

#define NETPEN_IOCTL_SET_POLICY      CTL_CODE(FILE_DEVICE_NETWORK, 0x800, METHOD_BUFFERED, FILE_WRITE_DATA)
#define NETPEN_IOCTL_CLEAR_POLICY    CTL_CODE(FILE_DEVICE_NETWORK, 0x801, METHOD_BUFFERED, FILE_WRITE_DATA)
#define NETPEN_IOCTL_BIND_PROCESS    CTL_CODE(FILE_DEVICE_NETWORK, 0x802, METHOD_BUFFERED, FILE_WRITE_DATA)
#define NETPEN_IOCTL_LOOKUP_FLOW     CTL_CODE(FILE_DEVICE_NETWORK, 0x803, METHOD_BUFFERED, FILE_READ_DATA)
#define NETPEN_IOCTL_GET_STATS       CTL_CODE(FILE_DEVICE_NETWORK, 0x804, METHOD_BUFFERED, FILE_READ_DATA)
#define NETPEN_IOCTL_LOOKUP_PROCESS  CTL_CODE(FILE_DEVICE_NETWORK, 0x805, METHOD_BUFFERED, FILE_READ_DATA)
#define NETPEN_IOCTL_SET_REDIRECT    CTL_CODE(FILE_DEVICE_NETWORK, 0x806, METHOD_BUFFERED, FILE_WRITE_DATA)

// WFP 对象 GUID：与用户态服务保持一致。
// {7A3F0E21-5B4C-4E6D-9A1F-2C8D5E6F70xx}
#define NETPEN_GUID_SUFFIX_PROVIDER 0x70FF
#define NETPEN_GUID_SUFFIX_SUBLAYER 0x7010
#define NETPEN_GUID_SUFFIX_CONNECT_V4 0x7001
#define NETPEN_GUID_SUFFIX_CONNECT_V6 0x7002
#define NETPEN_GUID_SUFFIX_FLOW_V4    0x7003
#define NETPEN_GUID_SUFFIX_FLOW_V6    0x7004
#define NETPEN_GUID_SUFFIX_REDIRECT_V4 0x7005
#define NETPEN_GUID_SUFFIX_REDIRECT_V6 0x7006