#!/usr/bin/env python3
"""link_rust.py - build the Rust crates under iw4x32/rust/ and link them into iw4x.dll.

    tools/premake5 vs2022
    python3 iw4x32/tools/link_rust.py        # between premake and msbuild; needs cargo, x64 only
    msbuild /p:Configuration=Release /p:Platform=x64 build/iw4x.sln

Each crate with a src/ folder is built as a static library for x86_64-pc-windows-msvc with the static C runtime (the
DLL is /MT) and added to the additional dependencies of build/iw4x.vcxproj. Running it again changes nothing."""
import glob, json, os, re, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TARGET = "x86_64-pc-windows-msvc"
TAG = "<AdditionalDependencies>"
# what the Rust standard library needs from Windows beyond the project's own list. synchronization.lib: Rust 1.99 put its
# own import of WaitOnAddress / WakeByAddress* into the static library, 1.100 leaves it to the linker (v2.59: LNK2001)
SYSTEM = "userenv.lib;synchronization.lib;"


def main():
    os.chdir(ROOT)
    proj = os.path.join("build", "iw4x.vcxproj")
    if not os.path.isfile(proj):
        sys.exit(f"link_rust: no {proj} - generate the project files with premake first")
    libs = []
    env = {**os.environ, "CARGO_TARGET_DIR": os.path.join(ROOT, "build", "rust"),
           "RUSTFLAGS": "-C target-feature=+crt-static"}
    for toml in sorted(glob.glob("iw4x32/rust/*/Cargo.toml")):
        if not os.path.isdir(os.path.join(os.path.dirname(toml), "src")):
            continue
        meta = json.loads(subprocess.check_output(["cargo", "metadata", "--no-deps", "--format-version", "1",
                                                   "--manifest-path", toml]))
        names = [t["name"].replace("-", "_") for p in meta["packages"] for t in p["targets"]
                 if "staticlib" in t.get("crate_types", [])]
        if not names:
            sys.exit(f"link_rust: {toml} has no staticlib target")
        subprocess.check_call(["cargo", "build", "--release", "--locked", "--target", TARGET, "--manifest-path", toml],
                              env=env)
        if not os.path.isfile(os.path.join("build", "rust", TARGET, "release", names[0] + ".lib")):
            sys.exit(f"link_rust: cargo left no {names[0]}.lib")
        libs.append(f"$(ProjectDir)rust\\{TARGET}\\release\\{names[0]}.lib;")
    text = open(proj, encoding="utf-8-sig", newline="").read()
    clean = re.sub(r"\$\(ProjectDir\)rust\\[^;<]*\.lib;", "", text).replace(TAG + SYSTEM, TAG).replace(TAG + "userenv.lib;", TAG)
    if libs:
        if TAG not in clean:
            sys.exit(f"link_rust: {proj} has no {TAG} to add the crates to")
        clean = clean.replace(TAG, TAG + "".join(libs) + SYSTEM)
    if clean != text:
        open(proj, "w", encoding="utf-8-sig", newline="").write(clean)
    print(f"link_rust: {len(libs)} crate(s) linked into iw4x.dll")


if __name__ == "__main__":
    main()
