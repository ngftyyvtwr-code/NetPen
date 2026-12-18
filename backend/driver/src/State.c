// State.c — 策略、内核进程树（哈希表 + lookaside）与流表管理（协议 v2）。
#include "NetPen.h"

NETPEN_CONTEXT g_NetPen;

static WCHAR NetPenUpcase(WCHAR c)
{
    return (c >= L'a' && c <= L'z') ? (WCHAR)(c - 32) : c;
}

static BOOLEAN NetPenCharEqual(WCHAR a, WCHAR b)
{
    return NetPenUpcase(a) == NetPenUpcase(b);
}

static BOOLEAN NetPenNameEqual(_In_ const WCHAR* a, _In_ const WCHAR* b)
{
    if (!a || !b) return FALSE;
    while (*a && *b) {
        if (!NetPenCharEqual(*a, *b)) return FALSE;
        ++a; ++b;
    }
    return *a == 0 && *b == 0;
}

// 路径比较：规则 C:\Program Files\X\a.exe 与内核 \Device\HarddiskVolume3\Program Files\X\a.exe
// 比较去掉盘符后的后缀；两边都没有盘符时按全串比较。
static BOOLEAN NetPenPathMatch(_In_ const WCHAR* rulePath, _In_ const WCHAR* imagePath)
{
    const WCHAR* rp = rulePath;
    const WCHAR* ip = imagePath;
    SIZE_T rl, il;
    if (!rp || !ip || !*rp || !*ip) return FALSE;
    if (rp[1] == L':') rp += 2;
    if (rp[0] == L'\\' && ip[0] == L'\\') {
        rl = wcslen(rp);
        il = wcslen(ip);
        if (rl > il) return FALSE;
        return NetPenNameEqual(ip + (il - rl), rp);
    }
    return NetPenNameEqual(rp, ip);
}

static BOOLEAN NetPenContainsNoCase(_In_ const WCHAR* haystack, _In_ const WCHAR* needle)
{
    SIZE_T hl, nl, i;
    if (!needle || !*needle) return TRUE;
    if (!haystack) return FALSE;
    hl = wcslen(haystack);
    nl = wcslen(needle);
    if (nl > hl) return FALSE;
    for (i = 0; i + nl <= hl; ++i) {
        SIZE_T j = 0;
        while (j < nl && NetPenCharEqual(haystack[i + j], needle[j])) ++j;
        if (j == nl) return TRUE;
    }
    return FALSE;
}

static VOID NetPenCopyBounded(_In_opt_ PCUNICODE_STRING src, _Out_writes_(cap) WCHAR* dst, _In_ SIZE_T cap)
{
    SIZE_T n = 0;
    dst[0] = 0;
    if (!src || !src->Buffer || cap == 0) return;
    n = src->Length / sizeof(WCHAR);
    if (n >= cap) n = cap - 1;
    if (n) RtlCopyMemory(dst, src->Buffer, n * sizeof(WCHAR));
    dst[n] = 0;
}

static VOID NetPenBaseNameOf(_In_ const WCHAR* path, _Out_writes_(cap) WCHAR* base, _In_ SIZE_T cap)
{
    const WCHAR* p = path;
    const WCHAR* last = path;
    SIZE_T n;
    while (*p) {
        if (*p == L'\\' || *p == L'/') last = p + 1;
        ++p;
    }
    if (!*last) last = path;
    n = wcslen(last);
    if (n >= cap) n = cap - 1;
    RtlCopyMemory(base, last, n * sizeof(WCHAR));
    base[n] = 0;
}

static ULONG NetPenProcessBucket(_In_ ULONG pid)
{
    return (pid * 2654435761u) >> 24;
}

static NETPEN_PROCESS_ENTRY* NetPenFindProcessLocked(_In_ ULONG pid)
{
    ULONG b = NetPenProcessBucket(pid);
    LIST_ENTRY* head = &g_NetPen.processHash[b];
    LIST_ENTRY* p;
    for (p = head->Flink; p != head; p = p->Flink) {
        NETPEN_PROCESS_ENTRY* e = CONTAINING_RECORD(p, NETPEN_PROCESS_ENTRY, HashLink);
        if ((ULONG)(ULONG_PTR)e->Pid == pid) return e;
    }
    return NULL;
}

static VOID NetPenFreeProcessEntry(_Inout_ NETPEN_PROCESS_ENTRY* e)
{
    if (!e) return;
    if (e->Process) {
        ObDereferenceObject(e->Process);
        e->Process = NULL;
    }
    if (g_NetPen.ProcessLookasideReady)
        ExFreeToNPagedLookasideList(&g_NetPen.ProcessLookaside, e);
    else
        ExFreePoolWithTag(e, NETPEN_TAG);
}

static BOOLEAN NetPenFindRuleByPolicyLocked(_In_ ULONG policyId, _Out_opt_ NETPEN_RULE* rule)
{
    ULONG i, n = g_NetPen.policy.ruleCount;
    if (n > NETPEN_MAX_RULES) n = NETPEN_MAX_RULES;
    for (i = 0; i < n; ++i) {
        if (g_NetPen.policy.rules[i].policyId == policyId) {
            if (rule) *rule = g_NetPen.policy.rules[i];
            return TRUE;
        }
    }
    return FALSE;
}

// 按规则顺序匹配：完整路径（兼容 \Device\HarddiskVolumeN 前缀）、映像名、命令行子串。
static BOOLEAN NetPenMatchRuleLocked(_In_ const WCHAR* base, _In_ const WCHAR* fullPath,
                                     _In_ const WCHAR* cmdLine, _Out_ ULONG* policyId)
{
    ULONG i, n = g_NetPen.policy.ruleCount;
    if (n > NETPEN_MAX_RULES) n = NETPEN_MAX_RULES;
    for (i = 0; i < n; ++i) {
        const NETPEN_RULE* r = &g_NetPen.policy.rules[i];
        if ((r->flags & NETPEN_RULE_FLAG_FULL_PATH) && r->imagePath[0]) {
            if (!NetPenPathMatch(r->imagePath, fullPath)) continue;
        } else if (r->imageName[0]) {
            if (!NetPenNameEqual(base, r->imageName)) continue;
        } else if (r->imagePath[0]) {
            if (!NetPenPathMatch(r->imagePath, fullPath)) continue;
        } else {
            continue;
        }
        if ((r->flags & NETPEN_RULE_FLAG_CMDLINE) && r->cmdlineMatch[0]) {
            if (!NetPenContainsNoCase(cmdLine, r->cmdlineMatch)) continue;
        }
        *policyId = r->policyId;
        return TRUE;
    }
    return FALSE;
}

static ULONG NetPenResolvePolicyLocked(_In_ const WCHAR* base, _In_ const WCHAR* fullPath,
                                       _In_ const WCHAR* cmdLine, _In_ ULONG parentPid,
                                       _Out_ ULONG* sessionRoot, _In_ ULONG selfPid)
{
    ULONG pid = 0;
    NETPEN_PROCESS_ENTRY* parent = NetPenFindProcessLocked(parentPid);
    ULONG inherited = (parent && !(parent->Flags & NETPEN_PROC_FLAG_EXITED)) ? parent->PolicyId : 0;
    ULONG inheritedRoot = inherited ? (parent->SessionRoot ? parent->SessionRoot : parentPid) : 0;

    if (NetPenMatchRuleLocked(base, fullPath, cmdLine, &pid)) {
        *sessionRoot = inherited ? inheritedRoot : selfPid;
        return pid;
    }
    if (inherited) {
        *sessionRoot = inheritedRoot;
        return inherited;
    }
    // 父进程已退出但记录保留时仍允许继承它记录中的策略
    if (parent && (parent->Flags & NETPEN_PROC_FLAG_EXITED) && parent->PolicyId) {
        *sessionRoot = parent->SessionRoot ? parent->SessionRoot : parentPid;
        return parent->PolicyId;
    }
    *sessionRoot = 0;
    return 0;
}

// 策略更新后重算已有进程（4 轮让祖先→子进程顺序收敛）。
static VOID NetPenRecomputeProcessesLocked(VOID)
{
    ULONG pass, b;
    for (pass = 0; pass < 4; ++pass) {
        BOOLEAN changed = FALSE;
        for (b = 0; b < NETPEN_PROC_HASH_BUCKETS; ++b) {
            LIST_ENTRY* head = &g_NetPen.processHash[b];
            LIST_ENTRY* p;
            for (p = head->Flink; p != head; p = p->Flink) {
                NETPEN_PROCESS_ENTRY* e = CONTAINING_RECORD(p, NETPEN_PROCESS_ENTRY, HashLink);
                ULONG root = 0;
                ULONG pid = NetPenResolvePolicyLocked(e->ImageBase, e->ImagePath, e->CmdLine,
                                                      e->ParentPid, &root, (ULONG)(ULONG_PTR)e->Pid);
                if (e->PolicyId != pid || e->SessionRoot != root) {
                    e->PolicyId = pid;
                    e->SessionRoot = root;
                    changed = TRUE;
                }
            }
        }
        if (!changed) break;
    }
}

static VOID NetPenPruneExitedLocked(VOID)
{
    // 容量满时回收最老的已退出进程记录（按创建时间最小者）。
    ULONG b;
    NETPEN_PROCESS_ENTRY* oldest = NULL;
    LONGLONG oldestTime = 0x7FFFFFFFFFFFFFFFLL;
    for (b = 0; b < NETPEN_PROC_HASH_BUCKETS; ++b) {
        LIST_ENTRY* head = &g_NetPen.processHash[b];
        LIST_ENTRY* p;
        for (p = head->Flink; p != head; p = p->Flink) {
            NETPEN_PROCESS_ENTRY* e = CONTAINING_RECORD(p, NETPEN_PROCESS_ENTRY, HashLink);
            if ((e->Flags & NETPEN_PROC_FLAG_EXITED) && e->CreateTime < oldestTime) {
                oldest = e;
                oldestTime = e->CreateTime;
            }
        }
    }
    if (oldest) {
        RemoveEntryList(&oldest->HashLink);
        g_NetPen.processCount--;
        NetPenFreeProcessEntry(oldest);
    }
}

VOID NetPenStateInit(VOID)
{
    ULONG i;
    RtlZeroMemory(&g_NetPen, sizeof(g_NetPen));
    KeInitializeSpinLock(&g_NetPen.lock);
    for (i = 0; i < NETPEN_PROC_HASH_BUCKETS; ++i) InitializeListHead(&g_NetPen.processHash[i]);
    for (i = 0; i < NETPEN_FLOW_BUCKETS; ++i) InitializeListHead(&g_NetPen.flows[i]);
    g_NetPen.policy.version = NETPEN_PROTOCOL_VERSION;
    ExInitializeNPagedLookasideList(&g_NetPen.ProcessLookaside, NULL, NULL, 0,
                                    sizeof(NETPEN_PROCESS_ENTRY), NETPEN_TAG, 0);
    g_NetPen.ProcessLookasideReady = TRUE;
    ExInitializeNPagedLookasideList(&g_NetPen.FlowLookaside, NULL, NULL, 0,
                                    sizeof(NETPEN_FLOW_ENTRY), NETPEN_TAG, 0);
    g_NetPen.FlowLookasideReady = TRUE;
}

VOID NetPenStateCleanup(VOID)
{
    KIRQL oldIrql;
    LIST_ENTRY doomed;
    ULONG b;
    InitializeListHead(&doomed);

    KeAcquireSpinLock(&g_NetPen.lock, &oldIrql);
    for (b = 0; b < NETPEN_PROC_HASH_BUCKETS; ++b) {
        while (!IsListEmpty(&g_NetPen.processHash[b])) {
            LIST_ENTRY* p = RemoveHeadList(&g_NetPen.processHash[b]);
            NETPEN_PROCESS_ENTRY* e = CONTAINING_RECORD(p, NETPEN_PROCESS_ENTRY, HashLink);
            InsertTailList(&doomed, &e->HashLink);
        }
    }
    for (b = 0; b < NETPEN_FLOW_BUCKETS; ++b) {
        while (!IsListEmpty(&g_NetPen.flows[b])) {
            LIST_ENTRY* p = RemoveHeadList(&g_NetPen.flows[b]);
            NETPEN_FLOW_ENTRY* f = CONTAINING_RECORD(p, NETPEN_FLOW_ENTRY, Link);
            ExFreeToNPagedLookasideList(&g_NetPen.FlowLookaside, f);
        }
    }
    g_NetPen.processCount = 0;
    g_NetPen.flowCount = 0;
    KeReleaseSpinLock(&g_NetPen.lock, oldIrql);

    while (!IsListEmpty(&doomed)) {
        LIST_ENTRY* p = RemoveHeadList(&doomed);
        NETPEN_PROCESS_ENTRY* e = CONTAINING_RECORD(p, NETPEN_PROCESS_ENTRY, HashLink);
        NetPenFreeProcessEntry(e);
    }
    if (g_NetPen.ProcessLookasideReady) {
        ExDeleteNPagedLookasideList(&g_NetPen.ProcessLookaside);
        g_NetPen.ProcessLookasideReady = FALSE;
    }
    if (g_NetPen.FlowLookasideReady) {
        ExDeleteNPagedLookasideList(&g_NetPen.FlowLookaside);
        g_NetPen.FlowLookasideReady = FALSE;
    }
}

NTSTATUS NetPenSetPolicy(_In_ const NETPEN_POLICY* policy)
{
    KIRQL oldIrql;
    if (!policy) return STATUS_INVALID_PARAMETER;
    if (policy->version != NETPEN_PROTOCOL_VERSION) return STATUS_REVISION_MISMATCH;
    if (policy->ruleCount > NETPEN_MAX_RULES) return STATUS_INVALID_PARAMETER;

    KeAcquireSpinLock(&g_NetPen.lock, &oldIrql);
    RtlCopyMemory(&g_NetPen.policy, policy, sizeof(NETPEN_POLICY));
    g_NetPen.policy.version = NETPEN_PROTOCOL_VERSION;
    NetPenRecomputeProcessesLocked();
    KeReleaseSpinLock(&g_NetPen.lock, oldIrql);
    return STATUS_SUCCESS;
}

VOID NetPenClearPolicy(VOID)
{
    KIRQL oldIrql;
    KeAcquireSpinLock(&g_NetPen.lock, &oldIrql);
    g_NetPen.policy.ruleCount = 0;
    g_NetPen.policy.redirect.enabled = 0;
    NetPenRecomputeProcessesLocked();
    KeReleaseSpinLock(&g_NetPen.lock, oldIrql);
}

NTSTATUS NetPenSetRedirect(_In_ const NETPEN_REDIRECT_CONFIG* config)
{
    KIRQL oldIrql;
    if (!config) return STATUS_INVALID_PARAMETER;
    if (config->enabled && (config->relayPid == 0 || config->tcpPort == 0)) return STATUS_INVALID_PARAMETER;
    if (config->enabled && config->relayPid == (ULONG)(ULONG_PTR)PsGetCurrentProcessId()) return STATUS_INVALID_PARAMETER;
    KeAcquireSpinLock(&g_NetPen.lock, &oldIrql);
    g_NetPen.policy.redirect = *config;
    KeReleaseSpinLock(&g_NetPen.lock, oldIrql);
    return STATUS_SUCCESS;
}

BOOLEAN NetPenGetRedirectConfig(_Out_ NETPEN_REDIRECT_CONFIG* config)
{
    KIRQL oldIrql;
    if (!config) return FALSE;
    KeAcquireSpinLock(&g_NetPen.lock, &oldIrql);
    *config = g_NetPen.policy.redirect;
    KeReleaseSpinLock(&g_NetPen.lock, oldIrql);
    return config->enabled != 0;
}

NTSTATUS NetPenBindProcess(_In_ ULONG pid, _In_ ULONG policyId)
{
    KIRQL oldIrql;
    NETPEN_PROCESS_ENTRY* e = NULL;
    BOOLEAN valid;
    if (pid == 0) return STATUS_INVALID_PARAMETER;

    KeAcquireSpinLock(&g_NetPen.lock, &oldIrql);
    valid = NetPenFindRuleByPolicyLocked(policyId, NULL);
    if (valid) {
        e = NetPenFindProcessLocked(pid);
        if (e) {
            e->PolicyId = policyId;
            e->SessionRoot = pid;
        }
    }
    KeReleaseSpinLock(&g_NetPen.lock, oldIrql);
    if (!valid) return STATUS_INVALID_PARAMETER;
    return e ? STATUS_SUCCESS : STATUS_NOT_FOUND;
}

BOOLEAN NetPenLookupPolicyByPid(_In_ ULONG pid, _Out_ NETPEN_RULE* rule)
{
    KIRQL oldIrql;
    NETPEN_PROCESS_ENTRY* e;
    BOOLEAN ok = FALSE;
    if (!rule) return FALSE;
    KeAcquireSpinLock(&g_NetPen.lock, &oldIrql);
    e = NetPenFindProcessLocked(pid);
    if (e && !(e->Flags & NETPEN_PROC_FLAG_EXITED) && e->PolicyId != 0) {
        ok = NetPenFindRuleByPolicyLocked(e->PolicyId, rule);
    }
    KeReleaseSpinLock(&g_NetPen.lock, oldIrql);
    return ok;
}

VOID NetPenProcessNotify(_In_opt_ PEPROCESS process, _In_ ULONG pid, _In_ ULONG parentPid,
                         _In_opt_ PCUNICODE_STRING imageName, _In_opt_ PCUNICODE_STRING cmdLine,
                         _In_ BOOLEAN create)
{
    KIRQL oldIrql;
    NETPEN_PROCESS_ENTRY* e;
    NETPEN_PROCESS_ENTRY* old = NULL;
    PEPROCESS oldRef = NULL;
    WCHAR path[NETPEN_MAX_IMAGE_PATH];
    WCHAR base[NETPEN_MAX_IMAGE_NAME];
    WCHAR cmd[NETPEN_MAX_CMDLINE_MATCH];
    LONGLONG createTime = 0;

    if (!create) {
        KeAcquireSpinLock(&g_NetPen.lock, &oldIrql);
        e = NetPenFindProcessLocked(pid);
        if (e && !(e->Flags & NETPEN_PROC_FLAG_EXITED)) {
            e->Flags |= NETPEN_PROC_FLAG_EXITED;
            oldRef = e->Process;
            e->Process = NULL;
        }
        KeReleaseSpinLock(&g_NetPen.lock, oldIrql);
        if (oldRef) ObDereferenceObject(oldRef);
        return;
    }

    if (g_NetPen.processCount >= NETPEN_MAX_TRACKED_PROCESSES) {
        KeAcquireSpinLock(&g_NetPen.lock, &oldIrql);
        if (g_NetPen.processCount >= NETPEN_MAX_TRACKED_PROCESSES)
            NetPenPruneExitedLocked();
        KeReleaseSpinLock(&g_NetPen.lock, oldIrql);
        if (g_NetPen.processCount >= NETPEN_MAX_TRACKED_PROCESSES) return;
    }

    RtlZeroMemory(path, sizeof(path));
    RtlZeroMemory(base, sizeof(base));
    RtlZeroMemory(cmd, sizeof(cmd));
    NetPenCopyBounded(imageName, path, RTL_NUMBER_OF(path));
    NetPenBaseNameOf(path, base, RTL_NUMBER_OF(base));
    NetPenCopyBounded(cmdLine, cmd, RTL_NUMBER_OF(cmd));
    if (process) {
        createTime = PsGetProcessCreateTimeQuadPart(process);
        ObReferenceObject(process);   // 回调返回后由我们的引用维持
    }

    e = g_NetPen.ProcessLookasideReady
        ? (NETPEN_PROCESS_ENTRY*)ExAllocateFromNPagedLookasideList(&g_NetPen.ProcessLookaside)
        : (NETPEN_PROCESS_ENTRY*)ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(NETPEN_PROCESS_ENTRY), NETPEN_TAG);
    if (!e) {
        if (process) ObDereferenceObject(process);
        return;
    }
    RtlZeroMemory(e, sizeof(*e));
    e->Pid = (HANDLE)(ULONG_PTR)pid;
    e->ParentPid = parentPid;
    e->CreateTime = createTime;
    e->Process = process;
    RtlCopyMemory(e->ImagePath, path, sizeof(path));
    RtlCopyMemory(e->ImageBase, base, sizeof(base));
    RtlCopyMemory(e->CmdLine, cmd, sizeof(cmd));

    KeAcquireSpinLock(&g_NetPen.lock, &oldIrql);
    {
        ULONG root = 0;
        ULONG pol = NetPenResolvePolicyLocked(e->ImageBase, e->ImagePath, e->CmdLine,
                                              parentPid, &root, pid);
        e->PolicyId = pol;
        e->SessionRoot = root ? root : pid;
        // PID 复用：移除同一 PID 的旧记录（通常是已退出的 zombie 记录）
        old = NetPenFindProcessLocked(pid);
        if (old) {
            RemoveEntryList(&old->HashLink);
            g_NetPen.processCount--;
            oldRef = old->Process;
            old->Process = NULL;
        }
        InsertHeadList(&g_NetPen.processHash[NetPenProcessBucket(pid)], &e->HashLink);
        g_NetPen.processCount++;
    }
    KeReleaseSpinLock(&g_NetPen.lock, oldIrql);

    if (old) {
        if (oldRef) ObDereferenceObject(oldRef);
        if (g_NetPen.ProcessLookasideReady)
            ExFreeToNPagedLookasideList(&g_NetPen.ProcessLookaside, old);
        else
            ExFreePoolWithTag(old, NETPEN_TAG);
    }
}

static ULONG NetPenFlowBucket(_In_ const NETPEN_FLOW_KEY* key)
{
    ULONG h = key->protocol * 131u + key->localPort * 17u + key->remotePort;
    h ^= key->localAddr[0] * 2654435761u;
    h ^= key->remoteAddr[0] * 40503u;
    h ^= key->localAddr[1] ^ key->remoteAddr[1];
    h ^= (h >> 16);
    return h & (NETPEN_FLOW_BUCKETS - 1);
}

static BOOLEAN NetPenFlowKeyEqual(_In_ const NETPEN_FLOW_KEY* a, _In_ const NETPEN_FLOW_KEY* b)
{
    if (a->isV6 != b->isV6 || a->protocol != b->protocol ||
        a->localPort != b->localPort || a->remotePort != b->remotePort) return FALSE;
    if (a->isV6) {
        return RtlEqualMemory(a->localAddr, b->localAddr, 16) &&
               RtlEqualMemory(a->remoteAddr, b->remoteAddr, 16);
    }
    return a->localAddr[0] == b->localAddr[0] && a->remoteAddr[0] == b->remoteAddr[0];
}

NTSTATUS NetPenFlowInsert(_In_ const NETPEN_FLOW_KEY* key, _In_ const NETPEN_RULE* rule,
                          _In_ ULONG pid, _Out_ NETPEN_FLOW_ENTRY** entry)
{
    KIRQL oldIrql;
    NETPEN_FLOW_ENTRY* e = NULL;
    NETPEN_FLOW_ENTRY* result = NULL;
    ULONG b;
    if (!key || !rule || !entry) return STATUS_INVALID_PARAMETER;
    *entry = NULL;

    e = g_NetPen.FlowLookasideReady
        ? (NETPEN_FLOW_ENTRY*)ExAllocateFromNPagedLookasideList(&g_NetPen.FlowLookaside)
        : (NETPEN_FLOW_ENTRY*)ExAllocatePoolWithTag(NonPagedPoolNx, sizeof(NETPEN_FLOW_ENTRY), NETPEN_TAG);
    if (!e) return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(e, sizeof(*e));
    e->Magic = NETPEN_FLOW_MAGIC;
    e->Info.key = *key;
    e->Info.policyId = rule->policyId;
    e->Info.action = rule->action;
    e->Info.proxyPort = rule->proxyPort;
    e->Info.pid = pid;
    e->Info.policyVersion = g_NetPen.policy.policyVersion;
    KeQueryTickCount(&e->LastTick);

    b = NetPenFlowBucket(key);
    KeAcquireSpinLock(&g_NetPen.lock, &oldIrql);
    {
        LIST_ENTRY* head = &g_NetPen.flows[b];
        LIST_ENTRY* p;
        for (p = head->Flink; p != head; p = p->Flink) {
            NETPEN_FLOW_ENTRY* cur = CONTAINING_RECORD(p, NETPEN_FLOW_ENTRY, Link);
            if (NetPenFlowKeyEqual(&cur->Info.key, key)) {
                cur->Info = e->Info;
                result = cur;
                break;
            }
        }
        if (!result) {
            if (g_NetPen.flowCount >= NETPEN_MAX_FLOWS) {
                KeReleaseSpinLock(&g_NetPen.lock, oldIrql);
                if (g_NetPen.FlowLookasideReady)
                    ExFreeToNPagedLookasideList(&g_NetPen.FlowLookaside, e);
                else
                    ExFreePoolWithTag(e, NETPEN_TAG);
                return STATUS_INSUFFICIENT_RESOURCES;
            }
            InsertHeadList(head, &e->Link);
            g_NetPen.flowCount++;
            result = e;
            e = NULL;
        }
    }
    KeReleaseSpinLock(&g_NetPen.lock, oldIrql);
    if (e) {
        if (g_NetPen.FlowLookasideReady)
            ExFreeToNPagedLookasideList(&g_NetPen.FlowLookaside, e);
        else
            ExFreePoolWithTag(e, NETPEN_TAG);
    }
    *entry = result;
    return STATUS_SUCCESS;
}

VOID NetPenFlowRemove(_In_ UINT64 flowContext)
{
    KIRQL oldIrql;
    NETPEN_FLOW_ENTRY* e = (NETPEN_FLOW_ENTRY*)(ULONG_PTR)flowContext;
    if (!e) return;
    KeAcquireSpinLock(&g_NetPen.lock, &oldIrql);
    if (e->Magic == NETPEN_FLOW_MAGIC) {
        RemoveEntryList(&e->Link);
        g_NetPen.flowCount--;
        e->Magic = 0;
        KeReleaseSpinLock(&g_NetPen.lock, oldIrql);
        if (g_NetPen.FlowLookasideReady)
            ExFreeToNPagedLookasideList(&g_NetPen.FlowLookaside, e);
        else
            ExFreePoolWithTag(e, NETPEN_TAG);
        return;
    }
    KeReleaseSpinLock(&g_NetPen.lock, oldIrql);
}

NTSTATUS NetPenFlowLookup(_In_ const NETPEN_FLOW_KEY* key, _Out_ NETPEN_FLOW_INFO* info)
{
    KIRQL oldIrql;
    ULONG b;
    BOOLEAN found = FALSE;
    if (!key || !info) return STATUS_INVALID_PARAMETER;
    b = NetPenFlowBucket(key);
    KeAcquireSpinLock(&g_NetPen.lock, &oldIrql);
    {
        LIST_ENTRY* head = &g_NetPen.flows[b];
        LIST_ENTRY* p;
        for (p = head->Flink; p != head; p = p->Flink) {
            NETPEN_FLOW_ENTRY* e = CONTAINING_RECORD(p, NETPEN_FLOW_ENTRY, Link);
            if (NetPenFlowKeyEqual(&e->Info.key, key)) {
                *info = e->Info;
                found = TRUE;
                break;
            }
        }
    }
    KeReleaseSpinLock(&g_NetPen.lock, oldIrql);
    return found ? STATUS_SUCCESS : STATUS_NOT_FOUND;
}

NTSTATUS NetPenLookupProcess(_In_ ULONG pid, _Out_ NETPEN_PROCESS_INFO* info)
{
    KIRQL oldIrql;
    NETPEN_PROCESS_ENTRY* e;
    NETPEN_RULE rule;
    BOOLEAN found = FALSE;
    if (!info) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(info, sizeof(*info));

    KeAcquireSpinLock(&g_NetPen.lock, &oldIrql);
    e = NetPenFindProcessLocked(pid);
    if (e) {
        NETPEN_PROCESS_ENTRY* root;
        info->sessionRoot = e->SessionRoot ? e->SessionRoot : pid;
        info->processFlags = e->Flags;
        RtlCopyMemory(info->imageName, e->ImageBase, sizeof(info->imageName));
        if (e->PolicyId != 0 && !(e->Flags & NETPEN_PROC_FLAG_EXITED) &&
            NetPenFindRuleByPolicyLocked(e->PolicyId, &rule)) {
            info->policyId = rule.policyId;
            info->action = rule.action;
            info->proxyPort = rule.proxyPort;
            info->policyVersion = g_NetPen.policy.policyVersion;
            found = TRUE;
        }
        root = NetPenFindProcessLocked(info->sessionRoot);
        if (root) RtlCopyMemory(info->sessionImage, root->ImageBase, sizeof(info->sessionImage));
    }
    KeReleaseSpinLock(&g_NetPen.lock, oldIrql);
    return found ? STATUS_SUCCESS : STATUS_NOT_FOUND;
}

VOID NetPenGetStats(_Out_ NETPEN_STATS* stats)
{
    KIRQL oldIrql;
    if (!stats) return;
    RtlZeroMemory(stats, sizeof(*stats));
    KeAcquireSpinLock(&g_NetPen.lock, &oldIrql);
    stats->policyVersion = g_NetPen.policy.policyVersion;
    stats->ruleCount = g_NetPen.policy.ruleCount;
    stats->processCount = g_NetPen.processCount;
    stats->flowCount = g_NetPen.flowCount;
    KeReleaseSpinLock(&g_NetPen.lock, oldIrql);
    stats->permitted = (UINT64)g_NetPen.permitted;
    stats->blocked = (UINT64)g_NetPen.blocked;
    stats->tagged = (UINT64)g_NetPen.tagged;
    stats->redirectedTcp = (UINT64)g_NetPen.redirectedTcp;
    stats->redirectedDns = (UINT64)g_NetPen.redirectedDns;
    stats->udpDropped = (UINT64)g_NetPen.udpDropped;
}