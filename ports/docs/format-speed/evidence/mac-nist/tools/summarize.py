"""Summarize NIST STS finalAnalysisReport.txt files: python3 -I summarize.py report...
Per test: rows (templates/states), worst proportion, NIST minimum, rows below it,
uniformity P-VALUE min and rows < 0.0001, and lines flagged '*'."""
import math, re, sys

ROW = re.compile(r"^\s*((?:\d+\s+){10})(\S+\s*\*?)\s+(\d+)/(\d+)\s*(\*?)\s+(\S+)\s*$")


def minpass(n):
    if n == 0:
        return 0
    p = 0.99
    return p - 3 * math.sqrt(p * (1 - p) / n)


out = []
for path in sys.argv[1:]:
    name = path.rsplit("/", 1)[-1].replace(".finalAnalysisReport.txt", "")
    tests = {}
    flagged = []
    for line in open(path):
        m = ROW.match(line)
        if not m:
            continue
        pv_raw, k, n, pstar, test = m.group(2), int(m.group(3)), int(m.group(4)), m.group(5), m.group(6)
        pv = pv_raw.replace("*", "").strip()
        pvstar = "*" in pv_raw
        t = tests.setdefault(test, {"rows": 0, "worst": None, "below": 0, "pmin": None, "nonuni": 0, "n": set()})
        t["rows"] += 1
        t["n"].add(n)
        frac = k / n if n else 1
        if t["worst"] is None or frac < t["worst"][0] / max(t["worst"][1], 1):
            t["worst"] = (k, n)
        if n and k < math.floor(minpass(n) * n):
            t["below"] += 1
        if pv != "----":
            v = float(pv)
            t["pmin"] = v if t["pmin"] is None else min(t["pmin"], v)
            if v < 0.0001:
                t["nonuni"] += 1
        if pvstar or pstar:
            flagged.append(line.rstrip())
    out.append(f"\n=== {name} ===")
    out.append(f"{'test':26} rows  worst-prop  min-needed  rows<min  P-value(min)  non-uniform")
    total_below = total_nonuni = 0
    for test, t in tests.items():
        ns = sorted(t["n"])
        need = ", ".join(f"{math.floor(minpass(n) * n)}/{n}" for n in ns)
        pm = "----" if t["pmin"] is None else f"{t['pmin']:.6f}"
        out.append(f"{test:26} {t['rows']:4}  {t['worst'][0]:4}/{t['worst'][1]:<4}  {need:>10}  {t['below']:8}  {pm:>12}  {t['nonuni']:11}")
        total_below += t["below"]
        total_nonuni += t["nonuni"]
    rows = sum(t["rows"] for t in tests.values())
    out.append(f"TOTAL rows={rows} below-min-proportion={total_below} non-uniform(p<0.0001)={total_nonuni} starred={len(flagged)}")
    for f in flagged:
        out.append("  * " + f.strip())
print("\n".join(out))
