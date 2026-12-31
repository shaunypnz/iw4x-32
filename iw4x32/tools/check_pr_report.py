#!/usr/bin/env python3
"""check_pr_report.py N - the report an upstream-PR task must leave (pr_watch.py, owner 2026-11-29).

  iw4x32/reports/upstream-pr/PR-N.md   every heading below present, each with at least 2 lines of its own text
  iw4x32/reports/feature-ideas.md      one line "- PR-N: <idea> | value ... | effort ... | <status>"
  --self-test                          planted bad cases, each must fail
"""
import os, re, sys, tempfile

HEADINGS = ["Upstream change", "How upstream fixed it", "Our tree", "Our fix compared", "18-player assumptions",
            "Risk", "Feature idea"]
IDEA = r"^- PR-{n}: .{{10,}}\| *value *(low|med|high) *\| *effort *(S|M|L) *\| *\S"


def check(root, n):
    bad = []
    rp = os.path.join(root, "iw4x32", "reports", "upstream-pr", f"PR-{n}.md")
    try:
        text = open(rp, encoding="utf-8").read()
    except OSError:
        return [f"missing {os.path.relpath(rp, root)}"]
    parts = re.split(r"^## +", text, flags=re.M)
    found = {p.split("\n", 1)[0].strip(): p.split("\n", 1)[1] if "\n" in p else "" for p in parts[1:]}
    for h in HEADINGS:
        body = [l for l in found.get(h, "").splitlines() if l.strip()]
        if h not in found:
            bad.append(f"PR-{n}.md: no '## {h}'")
        elif len(body) < 2:
            bad.append(f"PR-{n}.md: '## {h}' has {len(body)} line(s) of text, needs 2")
    ip = os.path.join(root, "iw4x32", "reports", "feature-ideas.md")
    try:
        ideas = open(ip, encoding="utf-8").read()
    except OSError:
        ideas = ""
    if not re.search(IDEA.format(n=n), ideas, flags=re.M | re.I):
        bad.append(f"feature-ideas.md: no line '- PR-{n}: <idea> | value low/med/high | effort S/M/L | <status>'")
    return bad


def self_test():
    won = [0, 0]

    def gate(ok, what):
        print(("  ok   " if ok else "  FAIL ") + what)
        won[0 if ok else 1] += 1
    good = "".join(f"## {h}\nline one about {h}\nline two\n\n" for h in HEADINGS)
    idea = "- PR-7: a scoreboard ping column | value med | effort S | built, cvar cg_x\n"

    def tree(report, ideas):
        r = tempfile.mkdtemp(prefix="prrep.")
        os.makedirs(os.path.join(r, "iw4x32", "reports", "upstream-pr"))
        if report is not None:
            open(os.path.join(r, "iw4x32", "reports", "upstream-pr", "PR-7.md"), "w").write(report)
        if ideas is not None:
            open(os.path.join(r, "iw4x32", "reports", "feature-ideas.md"), "w").write(ideas)
        return r
    gate(check(tree(good, idea), 7) == [], "a complete report and idea line pass")
    gate(check(tree(None, idea), 7) != [], "no report fails")
    gate(check(tree(good.replace("## Risk\n", "## Risks\n"), idea), 7) != [], "a missing heading fails")
    gate(check(tree(good.replace("line one about Feature idea\nline two\n", ""), idea), 7) != [], "an empty section fails")
    gate(check(tree(good, None), 7) != [], "no feature-ideas.md fails")
    gate(check(tree(good, idea.replace("PR-7", "PR-8")), 7) != [], "an idea line for another PR fails")
    gate(check(tree(good, "- PR-7: x | value med | effort S | built\n"), 7) != [], "a one-word idea fails")
    print(f"\ncheck_pr_report self-test: {won[0]} passed, {won[1]} failed")
    return 0 if won[1] == 0 else 1


if __name__ == "__main__":
    if "--self-test" in sys.argv:
        sys.exit(self_test())
    if len(sys.argv) < 2 or not sys.argv[1].isdigit():
        sys.exit(__doc__)
    root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    problems = check(root, int(sys.argv[1]))
    for p in problems:
        print("check_pr_report:", p)
    print("check_pr_report: ok" if not problems else f"check_pr_report: {len(problems)} problem(s)")
    sys.exit(1 if problems else 0)
