#!/usr/bin/env python3
# Generates src/com/xiaoji/wifi/XiaojiWifiStubBase.java from aidl/com/xiaoji/wifi/IWifiManager.aidl (docs/network.md,
# N3b). Model: xiaoji_netd/gen_stub.py.
#
# The AIDL compiler numbers the methods by declaration order, so the copied AIDL must keep the framework's 159
# methods in the framework's order with the framework's oneway flags; this script checks the count and the method
# list against the framework's list when it is given the original (optional second argument). Every method gets a
# default answer: void does nothing, boolean is false, numbers are 0, arrays are empty, collections are empty
# (never null), String and other objects are null. XiaojiWifiService overrides the ones it answers.
#
#   python3 gen_wifi_stub.py [path/to/IWifiManager.aidl [path/to/framework/IWifiManager.aidl]]
import os
import re
import sys

EXPECTED_METHODS = 159
HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_AIDL = os.path.join(HERE, "aidl", "com", "xiaoji", "wifi", "IWifiManager.aidl")
OUT = os.path.join(HERE, "src", "com", "xiaoji", "wifi", "XiaojiWifiStubBase.java")

PRIMITIVES = {"boolean", "byte", "char", "short", "int", "long", "float", "double", "void"}
# Types the AIDL names without an import: AIDL built-ins and the classes this package defines.
BUILTIN = {
    "String": "String",
    "IBinder": "android.os.IBinder",
    "Bundle": "android.os.Bundle",
    "Map": "java.util.Map",
    "List": "java.util.List",
}
SAME_PACKAGE = {"IActionListener", "IOnWifiActivityEnergyInfoListener", "XjListSlice", "XjWifiInfo",
                "XjWifiConfiguration"}


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


def split_top(s, sep):
    out, depth, cur = [], 0, ""
    for ch in s:
        if ch in "<(":
            depth += 1
        elif ch in ">)":
            depth -= 1
        if ch == sep and depth == 0:
            out.append(cur.strip())
            cur = ""
        else:
            cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


def parse(path):
    text = strip_comments(open(path).read())
    text = re.sub(r"@\w+(\([^)]*\))?", " ", text)
    imports = {}
    for m in re.finditer(r"\bimport\s+([\w.]+)\s*;", text):
        fq = m.group(1)
        imports[fq.rsplit(".", 1)[1]] = fq
    head, _, body = text.partition("interface IWifiManager")
    body = body[body.index("{") + 1: body.rindex("}")]
    methods = []
    for decl in body.split(";"):
        decl = " ".join(decl.split())
        if not decl:
            continue
        m = re.match(r"^(oneway\s+)?(\S.*?)\s+(\w+)\s*\((.*)\)$", decl)
        if not m:
            sys.exit("cannot parse declaration: %r" % decl)
        oneway = bool(m.group(1))
        ret, name, params = m.group(2), m.group(3), m.group(4)
        plist = []
        for p in split_top(params, ","):
            p = re.sub(r"^(in|out|inout)\s+", "", p)
            ptype, pname = p.rsplit(None, 1)
            plist.append((ptype, pname))
        methods.append({"oneway": oneway, "ret": ret, "name": name, "params": plist})
    return imports, methods


def aidl_sig(m):
    return ("oneway " if m["oneway"] else "") + m["ret"] + " " + m["name"] + "(" + ", ".join(
        t + " " + n for t, n in m["params"]) + ")"


def jtype(t, imports):
    if t.endswith("[]"):
        return jtype(t[:-2], imports) + "[]"
    if "<" in t:
        base, rest = t.split("<", 1)
        args = split_top(rest[:-1], ",")
        return jtype(base, imports) + "<" + ", ".join(jtype(a, imports) for a in args) + ">"
    if t in PRIMITIVES:
        return t
    if t in BUILTIN:
        return BUILTIN[t]
    if t in SAME_PACKAGE:
        return "com.xiaoji.wifi." + t
    if "." in t:
        head, rest = t.split(".", 1)
        if head not in imports:
            sys.exit("unresolved type: " + t)
        return imports[head] + "." + rest
    if t in imports:
        return imports[t]
    sys.exit("unresolved type: " + t)


def default_body(ret, imports):
    if ret == "void":
        return None
    if ret == "boolean":
        return "return false;"
    if ret in PRIMITIVES:
        return "return 0;"
    if ret.endswith("[]"):
        return "return new %s[0];" % jtype(ret[:-2], imports)
    base = ret.split("<", 1)[0]
    if base == "List":
        return "return new java.util.ArrayList<>();"
    if base == "Map":
        return "return new java.util.HashMap<>();"
    return "return null;"


def main():
    aidl = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_AIDL
    imports, methods = parse(aidl)
    if len(methods) != EXPECTED_METHODS:
        sys.exit("expected %d IWifiManager methods, found %d" % (EXPECTED_METHODS, len(methods)))
    if len(sys.argv) > 2:
        _, framework = parse(sys.argv[2])
        # Types differ on purpose (callbacks become IBinder, ParceledListSlice becomes XjListSlice); the order,
        # names and oneway flags, which set the transaction codes, must not.
        if [(m["name"], m["oneway"], len(m["params"])) for m in framework] != \
                [(m["name"], m["oneway"], len(m["params"])) for m in methods]:
            sys.exit("method list differs from the framework's IWifiManager.aidl")

    lines = [
        "// GENERATED by xiaoji_wifi/gen_wifi_stub.py from aidl/com/xiaoji/wifi/IWifiManager.aidl. Do not edit.",
        "// Defaults for all %d IWifiManager methods (transaction N is the N-th method). XiaojiWifiService overrides the"
        % EXPECTED_METHODS,
        "// ones it answers. Collections and arrays are never null.",
        "package com.xiaoji.wifi;",
        "",
        "public abstract class XiaojiWifiStubBase extends IWifiManager.Stub {",
    ]
    for i, m in enumerate(methods):
        params = ", ".join("%s %s" % (jtype(t, imports), n) for t, n in m["params"])
        body = None if m["oneway"] else default_body(m["ret"], imports)
        ret = "void" if m["ret"] == "void" else jtype(m["ret"], imports)
        lines.append("")
        lines.append("    // TRANSACTION %d: %s" % (i + 1, aidl_sig(m)))
        lines.append("    @Override")
        if body is None:
            lines.append("    public %s %s(%s) {" % (ret, m["name"], params))
            lines.append("    }")
        else:
            lines.append("    public %s %s(%s) {" % (ret, m["name"], params))
            lines.append("        " + body)
            lines.append("    }")
    lines.append("}")
    lines.append("")
    with open(OUT, "w") as f:
        f.write("\n".join(lines))
    print("wrote %s (%d methods)" % (OUT, len(methods)))


if __name__ == "__main__":
    main()
