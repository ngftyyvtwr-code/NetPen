package com.netpen.mobile;

import java.util.concurrent.atomic.AtomicInteger;
import java.util.concurrent.atomic.AtomicLong;

/** 本机分流运行统计（同进程内 UI 直接读取）。 */
public class Stats {
    public final AtomicLong upBytes = new AtomicLong();
    public final AtomicLong downBytes = new AtomicLong();
    public final AtomicLong proxyConns = new AtomicLong();
    public final AtomicLong directConns = new AtomicLong();
    public final AtomicLong blockedConns = new AtomicLong();
    public final AtomicLong dnsQueries = new AtomicLong();
    public final AtomicInteger activeConns = new AtomicInteger();
    public volatile String lastDomain = "";
    public volatile String lastError = "";
    public volatile String upstream = "";
}