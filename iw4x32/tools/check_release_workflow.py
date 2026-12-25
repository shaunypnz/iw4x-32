#!/usr/bin/env python3
"""check_release_workflow.py - the x64 release workflow publishes exactly what the release pipeline checks:

    python3 iw4x32/tools/check_release_workflow.py [--root DIR] [--pipeline PATH] [--self-test]

Gates (each prints "workflow: <text>: ok" or "FAIL workflow: <text>: <why>"):
  - .github/workflows/iw4x32-release.yml parses as YAML and triggers on a pushed v* tag;
  - it builds x64 and nothing else: every msbuild step is Configuration=Release /p:Platform=x64, no Win32 / x86 /
    i686 build, matrix entry, artifact or path anywhere in it (owner 2026-12-20: x64 only);
  - the workflow name is the one release_pipeline.py polls (WORKFLOW = "IW4x-32 release"), and the publishing job
    carries it too;
  - the zip asset is IW4x-32-<tag>.zip (release_pipeline.py step_release: f"IW4x-32-{version}.zip") and holds the
    kit iw4x32/release/ under one top folder, so its dll sits at .../files/iw4x.dll (step_release looks for a name
    ending in files/iw4x.dll and compares it with the TESTED dll - so the zip must carry the committed dll: no build
    output is downloaded into the release job or copied into the kit);
  - latest.json and latest.json.sig are release assets and nothing regenerates or signs them (no make_latest, no
    redirect into latest.json, no signing tool);
  - warnings are errors: premake5.lua keeps fatalwarnings {"All"} and no msbuild step turns it off;
  - premake5's generate-buildinfo works: the runner's build runs it as a prebuild step and the local build does not
    (--no-buildinfo), so a Lua error in premake/revision.lua failed v2.58 on GitHub after every local check;
  - the Rust crates build with a pinned toolchain and link_rust.py links synchronization.lib (v2.59: the runner's newer
    Rust left three Windows functions unresolved that the local one brings along);
  - every dependency the x64 build links (premake5.lua's library list, upstream/premake/<name>.lua's directory)
    carries its licence: a LICENSE/COPYING/license file in its folder, its folder named in LEGAL, or a notice in
    iw4x32/licenses/<name>.txt with a "Licence:" line;
  - iw4x32/RELEASE_NOTES.md (the release text) has the @VERSION@ / @IW4X@ placeholders the workflow fills and says
    64-bit, and README.md has the iw4x32:* markers iw4x32/tools/update_readme.py rewrites.
--self-test plants a Win32 matrix entry, a renamed workflow/job, a workflow that signs, a missing licence (and a few
more) and must see each one fail while the real files pass.

Exits 1 with every failing gate. Standard library + PyYAML (the CI runner and the queue hosts both have it)."""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

try:
    import yaml
except ImportError:                                        # pragma: no cover - a host without PyYAML
    yaml = None

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_ROOT = os.path.dirname(os.path.dirname(HERE))
WF_REL = os.path.join(".github", "workflows", "iw4x32-release.yml")
# what release_pipeline.py checks, pinned for a host without it (CI): the live file wins when it is there
PINNED = {"workflow": "IW4x-32 release", "zip": "IW4x-32-{version}.zip", "dll_suffix": "files/iw4x.dll"}


def pipeline_candidates():
    """$IW4X32_RELEASE_PIPELINE, then the site config's release_pipeline (~/.config/iw4x32/site.json)"""
    out = [os.environ.get("IW4X32_RELEASE_PIPELINE") or ""]
    site = os.environ.get("IW4X32_SITE") or os.path.expanduser(os.path.join("~", ".config", "iw4x32", "site.json"))
    try:
        v = json.load(open(site, encoding="utf-8")).get("release_pipeline")
        if isinstance(v, str):
            out.append(os.path.expanduser(v))
    except (OSError, ValueError, AttributeError):
        pass
    return out
LICENCE_FILE = re.compile(r"^(LICEN[CS]E|COPYING|UNLICENSE)(\..*|-.*)?$|^license\.txt$", re.I)
SIGNERS = re.compile(r"\b(openssl\s+(dgst|pkeyutl|sign)|minisign|signify|gpg\b|ssh-keygen\s+-Y|"
                     r"sign_latest|make_latest|nacl|ed25519)", re.I)
NOT_X64 = re.compile(r"\b(Win32|x86(?!_64|-64)|i686|i386)\b")


# --------------------------------------------------------------------------- reading

def pipeline_expectations(path=None):
    """(expectations, where they came from): the live release_pipeline.py when readable, else the pinned copy"""
    for p in ([path] if path else pipeline_candidates()):
        if p and os.path.isfile(p):
            text = open(p, encoding="utf-8").read()
            exp = dict(PINNED)
            m = re.search(r'^WORKFLOW\s*=\s*"([^"]+)"', text, re.M)
            if m:
                exp["workflow"] = m.group(1)
            m = re.search(r'want\s*=\s*f"(IW4x-32-\{self\.version\}\.zip)"', text)
            if m:
                exp["zip"] = m.group(1).replace("self.version", "version")
            if 'endswith("files/iw4x.dll")' not in text:
                exp["dll_suffix"] = None                    # the pipeline changed: the gate says so
            return exp, p
    return dict(PINNED), "pinned (no release_pipeline.py on this host)"


def libraries(root):
    """[(name, directory under upstream/)] the x64 build links: premake5.lua's list + dxsdk (not mingw)"""
    text = open(os.path.join(root, "premake5.lua"), encoding="utf-8").read()
    m = re.search(r"local libraries\s*=\s*\{(.*?)\}", text, re.S)
    names = re.findall(r'"([^"]+)"', m.group(1)) if m else []
    names += re.findall(r'table\.insert\s*\(\s*libraries\s*,\s*"([^"]+)"\s*\)', text)
    out = []
    for n in names:
        lua = os.path.join(root, "upstream", "premake", n + ".lua")
        d = None
        if os.path.isfile(lua):
            lt = open(lua, encoding="utf-8").read()
            dm = re.search(r'directory\s*=\s*"([^"]+)"', lt) or \
                re.search(r'directory\s*=\s*path\.join\s*\(\s*_MAIN_SCRIPT_DIR\s*,\s*"upstream/([^"]+)"', lt)
            d = dm.group(1) if dm else None
        out.append((n, d))
    return out


def licence_of(root, name, d, legal):
    """where its licence is, or None"""
    if d:
        folder = os.path.join(root, "upstream", d)
        if os.path.isdir(folder):
            hit = sorted(f for f in os.listdir(folder) if LICENCE_FILE.match(f))
            if hit:
                return f"upstream/{d}/{hit[0]}"
        if f"upstream/{d}/" in legal or f"upstream/{d} " in legal:
            return "LEGAL"
    note = os.path.join(root, "iw4x32", "licenses", name + ".txt")
    if os.path.isfile(note) and re.search(r"^Licen[cs]e:\s*\S", open(note, encoding="utf-8").read(), re.M):
        return f"iw4x32/licenses/{name}.txt"
    return None


def buildinfo_error(root):
    """run premake/revision.lua the way the generate-buildinfo prebuild step does, into a temporary folder: '' or why
    it failed. The header is not left in the tree: the local build has its own (make_version_h.py)."""
    exe = os.path.join(DEFAULT_ROOT, "tools", "linux", "premake5")
    if not os.access(exe, os.X_OK):
        return "tools/linux/premake5 is missing or not executable"
    if not os.path.isfile(os.path.join(root, "premake", "revision.lua")):
        return "premake/revision.lua is missing"
    tmp = tempfile.mkdtemp(prefix="crw-info-")
    try:
        shutil.copytree(os.path.join(root, "premake"), os.path.join(tmp, "premake"))
        with open(os.path.join(tmp, "premake5.lua"), "w", encoding="utf-8") as f:
            f.write('local revision = dofile (path.join (_MAIN_SCRIPT_DIR, "premake/revision.lua"))\n'
                    'newaction { trigger = "probe", description = "probe", execute = function ()\n'
                    f'  revision.load ([[{DEFAULT_ROOT}]]):write (path.join (_MAIN_SCRIPT_DIR, "out"))\nend }}\n')
        r = subprocess.run([exe, "probe"], cwd=tmp, capture_output=True, text=True, timeout=60)
        if r.returncode:
            return ((r.stdout + r.stderr).strip().splitlines() or ["exit code %d" % r.returncode])[-1]
        text = open(os.path.join(tmp, "out", "version.hpp"), encoding="utf-8").read()
        for name, value in (("GIT_BRANCH", r'".+"'), ("REVISION", r"\d+"), ("REVISION_STR", r'"r\d+"'),
                            ("IW4X32_BUILD", r"\d+"), ("IW4X32_VERSION_STR", r'"IW4x-32 r\d+-\d+"')):
            if not re.search(rf"^#define {name} {value}$", text, re.M):
                return f"version.hpp has no usable {name}"
        return ""
    except (OSError, subprocess.SubprocessError) as e:
        return str(e)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


# --------------------------------------------------------------------------- gates

def gates(root, wf_text, exp, rows):
    def gate(what, ok, why=""):
        rows.append((bool(ok), what, why))

    wf = None
    if yaml is None:
        gate("parses as YAML", False, "PyYAML is not installed - pip install pyyaml")
    else:
        try:
            wf = yaml.safe_load(wf_text)
            gate("parses as YAML", isinstance(wf, dict), "the top level is not a mapping")
        except yaml.YAMLError as e:
            gate("parses as YAML", False, str(e).splitlines()[0])
    if not isinstance(wf, dict):
        return
    on = wf.get("on") or wf.get(True) or {}
    tags = list(((on.get("push") or {}) if isinstance(on, dict) else {}).get("tags") or [])
    gate("triggers on a pushed v* tag", "v*" in tags, f"on.push.tags is {tags}")

    jobs = wf.get("jobs") or {}
    steps = [(jn, s) for jn, j in jobs.items() for s in (j.get("steps") or [])]
    runs = [str(s.get("run") or "") for _, s in steps]
    builds = [r for r in runs if re.search(r"\bmsbuild\b", r)]
    gate("builds Release|x64", builds and all("Configuration=Release" in r and "Platform=x64" in r for r in builds),
         "msbuild steps: %s" % (builds or "none"))
    gate("builds x64 and nothing else", not NOT_X64.search(wf_text),
         "names %r - no 32-bit build, matrix entry, artifact or path" % (NOT_X64.search(wf_text) or [""])[0])

    gate(f'the workflow is named "{exp["workflow"]}" (release_pipeline.py polls runs by it)',
         wf.get("name") == exp["workflow"], f"name: {wf.get('name')!r}")
    pub = [jn for jn, s in steps if "ncipollo/release-action" in str(s.get("uses") or "")]
    pub_job = jobs.get(pub[0]) if pub else None
    gate(f'the publishing job is named "{exp["workflow"]}"',
         pub_job is not None and pub_job.get("name") == exp["workflow"],
         "no ncipollo/release-action step" if not pub else f"job {pub[0]} is named {pub_job.get('name')!r}")

    zip_pat = exp["zip"].replace("{version}", "${GITHUB_REF_NAME}")
    packs = [r for r in runs if "zip " in r and "iw4x32/release" in r]
    pack = packs[0] if packs else ""
    zip_cmd = re.search(r'\bzip\s+-\S+\s+"?\.\./' + re.escape(zip_pat) + r'"?\s+IW4x-32\b', pack)
    gate(f"zips the kit as {exp['zip']}", zip_cmd and re.search(r"cp -a iw4x32/release/\.\s+stage/IW4x-32/", pack),
         "no step copies iw4x32/release/ into stage/IW4x-32 and zips it as %s" % zip_pat)
    gate("the zip's dll path ends in files/iw4x.dll (what step_release reads)",
         exp["dll_suffix"] == "files/iw4x.dll" and os.path.isfile(os.path.join(root, "iw4x32", "release", "files", "iw4x.dll")),
         "release_pipeline.py no longer looks for files/iw4x.dll" if exp["dll_suffix"] is None
         else "iw4x32/release/files/iw4x.dll is not in the tree")
    rel_steps = [s for jn, s in steps if jobs.get(jn) is pub_job]
    rel_text = "\n".join(str(s.get("run") or "") + " " + str(s.get("uses") or "") for s in rel_steps)
    gate("the zip carries the committed, tested dll (no build output in the release job)",
         pub_job is not None and "download-artifact" not in rel_text and
         not re.search(r"build/bin/\S*\s+(\S*/)?(iw4x32/release|stage)", rel_text),
         "the release job downloads or copies a build output into the kit")

    artifacts = ""
    for _, s in steps:
        w = s.get("with") or {}
        if "ncipollo/release-action" in str(s.get("uses") or ""):
            artifacts = str(w.get("artifacts") or "")
    names = [a.strip() for a in artifacts.split(",")]
    gate("latest.json and latest.json.sig are release assets",
         "latest.json" in names and "latest.json.sig" in names, f"artifacts: {artifacts!r}")
    gate(f"{exp['zip']} is a release asset", "IW4x-32-*.zip" in names, f"artifacts: {artifacts!r}")
    writes = [r for r in runs if re.search(r">\s*latest\.json(\.sig)?\b|\bmake_latest\b", r)]
    gate("latest.json is not regenerated", not writes, f"a step writes it: {writes[:1]}")
    signs = [r for r in runs if SIGNERS.search(r)]
    gate("the workflow never signs", not signs, f"a step signs: {signs[:1]}")

    premake = open(os.path.join(root, "premake5.lua"), encoding="utf-8").read()
    off = [r for r in builds if re.search(r"TreatWarningAsError\s*=\s*false|/WX-|warnings?\s*off", r, re.I)]
    gate("warnings are errors (premake5.lua fatalwarnings {\"All\"}, not turned off)",
         re.search(r'^\s*fatalwarnings\s*\{\s*"All"\s*\}', premake, re.M) and not off,
         "premake5.lua lost fatalwarnings {\"All\"}" if not off else f"msbuild turns it off: {off[0]}")

    pins = [str((s.get("env") or {}).get("RUSTUP_TOOLCHAIN") or "") for _, s in steps if "link_rust.py" in str(s.get("run") or "")]
    gate("the Rust crates build with a pinned Rust version", pins and all(re.fullmatch(r"\d+\.\d+\.\d+", p) for p in pins),
         f"RUSTUP_TOOLCHAIN of the link_rust.py step: {pins}")
    lr = os.path.join(root, "iw4x32", "tools", "link_rust.py")
    gate("link_rust.py links synchronization.lib", os.path.isfile(lr) and
         re.search(r'^SYSTEM = ".*\bsynchronization\.lib;', open(lr, encoding="utf-8").read(), re.M),
         "a Rust that does not bundle WaitOnAddress leaves it unresolved")

    err = buildinfo_error(root)
    gate("premake5 generate-buildinfo (the runner's prebuild step) writes version.hpp", not err, err)

    legal_path = os.path.join(root, "LEGAL")
    legal = open(legal_path, encoding="utf-8").read() if os.path.isfile(legal_path) else ""
    libs = libraries(root)
    gate("the build's library list is readable", len(libs) >= 5, f"premake5.lua: {libs}")
    for name, d in libs:
        where = licence_of(root, name, d, legal)
        gate(f"dependency {name} ({'upstream/' + d if d else '?'}) carries its licence{' (' + where + ')' if where else ''}",
             where, "no licence file in its folder, no LEGAL entry, no iw4x32/licenses/%s.txt" % name)

    notes_p = os.path.join(root, "iw4x32", "RELEASE_NOTES.md")
    notes = open(notes_p, encoding="utf-8").read() if os.path.isfile(notes_p) else ""
    gate("iw4x32/RELEASE_NOTES.md has @VERSION@ and @IW4X@ and says 64-bit",
         "@VERSION@" in notes and "@IW4X@" in notes and "64-bit" in notes
         and not NOT_X64.search(notes.replace("backup-x86", "")),     # backup-x86\: where the old 32-bit copies go
         "missing, a placeholder missing, or not the x64 text")
    readme_p = os.path.join(root, "README.md")
    readme = open(readme_p, encoding="utf-8").read() if os.path.isfile(readme_p) else ""
    gate("README.md has the iw4x32 markers update_readme.py rewrites and says 64-bit",
         all(f"<!--iw4x32:{k}-->" in readme for k in ("slots", "version", "iw4x", "patches")) and "64-bit" in readme
         and os.path.isfile(os.path.join(root, "iw4x32", "tools", "update_readme.py")),
         "a marker, the 64-bit wording or iw4x32/tools/update_readme.py is missing")


def run(root, wf_text, exp):
    rows = []
    gates(root, wf_text, exp, rows)
    return rows


def report(rows):
    for ok, what, why in rows:
        print(f"workflow: {what}: ok" if ok else f"FAIL workflow: {what}: {why}")
    bad = sum(1 for ok, _, _ in rows if not ok)
    return bad


# --------------------------------------------------------------------------- self-test

def licence_tree(root, dest):
    """a copy of what the licence gate reads (premake files, licence files, LEGAL, notices) - not the sources"""
    shutil.copy2(os.path.join(root, "premake5.lua"), dest)
    for f in ("LEGAL", "README.md"):
        if os.path.isfile(os.path.join(root, f)):
            shutil.copy2(os.path.join(root, f), dest)
    shutil.copytree(os.path.join(root, "upstream", "premake"), os.path.join(dest, "upstream", "premake"))
    shutil.copytree(os.path.join(root, "premake"), os.path.join(dest, "premake"))
    for _, d in libraries(root):
        if not d:
            continue
        src = os.path.join(root, "upstream", d)
        os.makedirs(os.path.join(dest, "upstream", d), exist_ok=True)
        if os.path.isdir(src):
            for f in os.listdir(src):
                if LICENCE_FILE.match(f) and os.path.isfile(os.path.join(src, f)):
                    shutil.copy2(os.path.join(src, f), os.path.join(dest, "upstream", d, f))
    for sub in (os.path.join("iw4x32", "licenses"), os.path.join("iw4x32", "release", "files")):
        os.makedirs(os.path.join(dest, sub), exist_ok=True)
    for f in os.listdir(os.path.join(root, "iw4x32", "licenses")):
        shutil.copy2(os.path.join(root, "iw4x32", "licenses", f), os.path.join(dest, "iw4x32", "licenses", f))
    open(os.path.join(dest, "iw4x32", "release", "files", "iw4x.dll"), "wb").write(b"MZ")
    shutil.copy2(os.path.join(root, "iw4x32", "RELEASE_NOTES.md"), os.path.join(dest, "iw4x32", "RELEASE_NOTES.md"))
    os.makedirs(os.path.join(dest, "iw4x32", "tools"), exist_ok=True)
    open(os.path.join(dest, "iw4x32", "tools", "update_readme.py"), "w").close()
    shutil.copy2(os.path.join(root, "iw4x32", "tools", "link_rust.py"), os.path.join(dest, "iw4x32", "tools", "link_rust.py"))


def self_test(root, exp):
    wf = open(os.path.join(root, WF_REL), encoding="utf-8").read()
    problems = []
    good = run(root, wf, exp)
    if report([r for r in good if not r[0]]):
        problems.append("the real workflow does not pass - fix it before trusting the plants")

    def plant(label, text, gate_part, tree_edit=None):
        tmp = tempfile.mkdtemp(prefix="crw-")
        try:
            licence_tree(root, tmp)
            if tree_edit:
                tree_edit(tmp)
            if text == wf and not tree_edit:
                problems.append(f"plant '{label}' changed nothing")
                return
            rows = run(tmp, text, exp)
            hit = [w for ok, w, _ in rows if not ok and gate_part in w]
            if not hit:
                problems.append(f"plant '{label}' was not caught by the '{gate_part}' gate")
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    sub = lambda a, b: wf.replace(a, b, 1) if a in wf else None
    plants = [
        ("Win32 matrix entry", sub("    runs-on: windows-2022\n",
                                   "    runs-on: windows-2022\n    strategy:\n      matrix:\n        platform: [x64, Win32]\n"),
         "nothing else"),
        ("a Win32 msbuild", sub("/p:Platform=x64", "/p:Platform=Win32"), "Release|x64"),
        ("renamed workflow", sub("name: IW4x-32 release\n", "name: IW4x-32 publish\n"), "the workflow is named"),
        ("renamed publishing job", sub("    name: IW4x-32 release\n", "    name: Publish\n"), "the publishing job"),
        ("a workflow that signs", sub("      - name: Pack the kit",
                                      "      - name: Sign\n        run: openssl pkeyutl -sign -inkey k.pem -in latest.json "
                                      "-out latest.json.sig\n\n      - name: Pack the kit"), "never signs"),
        ("latest.json regenerated", sub("      - name: Pack the kit",
                                        "      - name: Manifest\n        run: python3 iw4x32/tools/make_latest.py "
                                        "> latest.json\n\n      - name: Pack the kit"), "not regenerated"),
        ("sig not an asset", sub("latest.json,latest.json.sig,", "latest.json,"), "release assets"),
        ("zip renamed", sub('"../IW4x-32-${GITHUB_REF_NAME}.zip"', '"../kit-${GITHUB_REF_NAME}.zip"'), "zips the kit"),
        ("built dll packed", sub("      - name: Pack the kit",
                                 "      - uses: actions/download-artifact@v4\n        with:\n          name: x\n\n"
                                 "      - name: Pack the kit"), "committed, tested dll"),
        ("warnings off", sub("build/iw4x.sln", "/p:TreatWarningAsError=false build/iw4x.sln"), "warnings are errors"),
        ("the runner's own Rust", sub('RUSTUP_TOOLCHAIN: "1.99.0"', 'RUST_BACKTRACE: "1"'), "pinned Rust"),
        ("broken YAML", wf + "\n  : : [\n", "parses as YAML"),
    ]
    for label, text, part in plants:
        if text is None:
            problems.append(f"plant '{label}': its anchor text is not in the workflow any more")
            continue
        plant(label, text, part)

    def drop_licence(tmp):
        for name, d in libraries(root):
            if name == "zlib":
                for f in os.listdir(os.path.join(tmp, "upstream", d)):
                    os.remove(os.path.join(tmp, "upstream", d, f))

    def drop_notice(tmp):
        os.remove(os.path.join(tmp, "iw4x32", "licenses", "sqlite.txt"))

    def drop_legal(tmp):
        os.remove(os.path.join(tmp, "LEGAL"))

    def bare_notice(tmp):
        open(os.path.join(tmp, "iw4x32", "licenses", "dxsdk.txt"), "w").write("dxsdk - see upstream\n")

    plant("a missing licence file (zlib)", wf, "dependency zlib", drop_licence)
    plant("a missing licence notice (sqlite)", wf, "dependency sqlite", drop_notice)
    plant("LEGAL gone (the font's OFL text)", wf, "dependency fonts", drop_legal)
    plant("a notice without a Licence: line (dxsdk)", wf, "dependency dxsdk", bare_notice)
    plant("fatalwarnings removed", wf, "warnings are errors",
          lambda t: open(os.path.join(t, "premake5.lua"), "w").write(
              open(os.path.join(root, "premake5.lua"), encoding="utf-8").read().replace('fatalwarnings {"All"}', "")))
    plant("32-bit release notes", wf, "RELEASE_NOTES",
          lambda t: open(os.path.join(t, "iw4x32", "RELEASE_NOTES.md"), "w").write("Win32 build @VERSION@ @IW4X@\n"))

    def drop_sync(tmp):
        p = os.path.join(tmp, "iw4x32", "tools", "link_rust.py")
        text = open(p, encoding="utf-8").read()
        open(p, "w", encoding="utf-8").write(text.replace('"userenv.lib;synchronization.lib;"', '"userenv.lib;"'))

    plant("synchronization.lib gone (v2.59)", wf, "synchronization.lib", drop_sync)

    def break_buildinfo(tmp):
        p = os.path.join(tmp, "premake", "revision.lua")
        text = open(p, encoding="utf-8").read()
        open(p, "w", encoding="utf-8").write(text.replace("self.name_rev_ ..", "self.name_rev .."))

    plant("a nil field in the version script (v2.58)", wf, "generate-buildinfo", break_buildinfo)

    if problems:
        print("self-test FAILED:")
        for p in problems:
            print("  " + p)
        return 1
    print(f"self-test ok: the real workflow passes {len(good)} gates and every one of the "
          f"{len(plants) + 8} planted bad cases fails its gate")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--root", default=DEFAULT_ROOT)
    ap.add_argument("--pipeline", default=None, help="release_pipeline.py to read (default: $IW4X32_RELEASE_PIPELINE, site config release_pipeline, else pinned)")
    ap.add_argument("--self-test", action="store_true")
    a = ap.parse_args()
    exp, src = pipeline_expectations(a.pipeline)
    print(f"check_release_workflow: pipeline expectations from {src}")
    if a.self_test:
        return self_test(a.root, exp)
    wf_path = os.path.join(a.root, WF_REL)
    if not os.path.isfile(wf_path):
        print(f"FAIL workflow: {WF_REL}: missing")
        return 1
    rows = run(a.root, open(wf_path, encoding="utf-8").read(), exp)
    bad = report(rows)
    print(f"check_release_workflow: {'ok' if not bad else 'FAILED'} - {len(rows) - bad} of {len(rows)} gates pass")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
