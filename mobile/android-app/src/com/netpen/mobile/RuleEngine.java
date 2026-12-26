package com.netpen.mobile;

import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/** 域名规则：每行 `域名模式 proxy|direct|block`，支持 *.example.com、example.com、*。 */
public class RuleEngine {
    public static final int PROXY = 1;
    public static final int DIRECT = 2;
    public static final int BLOCK = 3;

    public static class Rule {
        public final String pattern;
        public final int action;
        public Rule(String p, int a) { pattern = p; action = a; }
    }

    private final List<Rule> rules = new ArrayList<>();

    public static int parseAction(String s) {
        if (s == null) return 0;
        String t = s.trim().toLowerCase(Locale.US);
        if (t.equals("proxy") || t.equals("allow") || t.equals("走代理")) return PROXY;
        if (t.equals("direct") || t.equals("直连")) return DIRECT;
        if (t.equals("block") || t.equals("deny") || t.equals("禁止")) return BLOCK;
        return 0;
    }

    public static RuleEngine parse(String text) {
        RuleEngine e = new RuleEngine();
        if (text == null) return e;
        String[] lines = text.replace("\r", "").split("\n");
        for (String raw : lines) {
            String line = raw.trim();
            if (line.isEmpty() || line.startsWith("#")) continue;
            String[] parts = line.split("\\s+");
            if (parts.length < 2) continue;
            int act = parseAction(parts[1]);
            if (act == 0) continue;
            String pat = parts[0].toLowerCase(Locale.US);
            e.rules.add(new Rule(pat, act));
        }
        return e;
    }

    public int decide(String host, int defaultAction) {
        if (host == null || host.isEmpty()) return defaultAction;
        String h = host.toLowerCase(Locale.US);
        if (h.endsWith(".")) h = h.substring(0, h.length() - 1);
        for (Rule r : rules) {
            if (matches(r.pattern, h)) return r.action;
        }
        return defaultAction;
    }

    public static boolean matches(String pattern, String host) {
        if (pattern.equals("*")) return true;
        if (pattern.startsWith("*.")) {
            String base = pattern.substring(2);
            return host.equals(base) || host.endsWith("." + base);
        }
        if (pattern.startsWith(".")) {
            String base = pattern.substring(1);
            return host.equals(base) || host.endsWith("." + base);
        }
        return host.equals(pattern) || host.endsWith("." + pattern);
    }

    public int size() { return rules.size(); }
}