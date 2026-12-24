#!/usr/bin/env python3
"""
check_mvfg.py - the MVFG frame generator, checked without a GPU or a window.

    python3 iw4x32/vkrender/tools/check_mvfg.py

IW4x-32.

One line per gate, exit 0 when all are ok:

  spv       src/post/mvfg_spv.h is what the GLSL compiles to now (gen_mvfg_shaders.py --check)
  warnings  src/post/mvfg_vk.c builds with -Wall -Wextra -Werror (the DLL build is /W4 /WX)
  probe     tools/mvfg_probe.c runs the generator on lavapipe over a scene whose answer is known - its gates follow
  validate  with the Khronos validation layer installed, the run printed no validation error

Headless by design (AGENTS.md: nothing graphical on this VM): lavapipe is a CPU Vulkan device and nothing opens a
window. The GPU box's RX 570 is still where a generated frame of the game gets looked at.
"""
import glob
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
VKRENDER = os.path.dirname(HERE)
INCLUDE = os.path.join(VKRENDER, "include")
MVFG_C = os.path.join(VKRENDER, "src", "post", "mvfg_vk.c")
PROBE_C = os.path.join(HERE, "mvfg_probe.c")

failed = 0


def line(name, ok, msg):
    global failed
    print("check_mvfg %-8s %s  %s" % (name, "ok" if ok else "FAIL", msg))
    if not ok:
        failed += 1


def first_existing(patterns):
    for pattern in patterns:
        found = sorted(glob.glob(pattern))
        if found:
            return found[0]
    return None


def main():
    gen = subprocess.run([sys.executable, os.path.join(HERE, "gen_mvfg_shaders.py"), "--check"],
                         capture_output=True, text=True)
    said = (gen.stdout + gen.stderr).strip().splitlines()
    line("spv", gen.returncode == 0, said[-1] if said else "no output")

    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        line("warnings", False, "no C compiler")
        return 1
    work = tempfile.mkdtemp(prefix="iw4x32-mvfg-check-")
    try:
        obj = os.path.join(work, "mvfg_vk.o")
        build = subprocess.run([cc, "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror", "-I" + INCLUDE, "-c", MVFG_C,
                                "-o", obj], capture_output=True, text=True)
        line("warnings", build.returncode == 0,
             "mvfg_vk.c clean" if build.returncode == 0 else (build.stderr.strip().splitlines() or ["?"])[0])
        if build.returncode != 0:
            print(build.stderr)
            return 1
        exe = os.path.join(work, "mvfg_probe")
        build = subprocess.run([cc, "-std=c99", "-O2", "-Wall", "-I" + INCLUDE, PROBE_C, obj, "-o", exe, "-ldl", "-lm"],
                               capture_output=True, text=True)
        if build.returncode != 0:
            line("probe", False, "does not build: " + (build.stderr.strip().splitlines() or ["?"])[0])
            print(build.stderr)
            return 1

        icd = first_existing(["/usr/share/vulkan/icd.d/lvp_icd*.json", "/etc/vulkan/icd.d/lvp_icd*.json"])
        if not icd:
            line("probe", False, "no lavapipe ICD (mesa-vulkan-drivers) to run on")
            return 1
        env = dict(os.environ, VK_ICD_FILENAMES=icd, VK_DRIVER_FILES=icd)
        validate = first_existing(["/usr/share/vulkan/explicit_layer.d/*khronos_validation*.json",
                                   "/etc/vulkan/explicit_layer.d/*khronos_validation*.json"]) is not None
        if validate:
            env["VK_INSTANCE_LAYERS"] = "VK_LAYER_KHRONOS_validation"
        run = subprocess.run([exe], capture_output=True, text=True, env=env, timeout=900)
        for text in run.stdout.strip().splitlines():
            print("  " + text)
        if run.returncode not in (0, 1):
            print(run.stderr.strip())
        line("probe", run.returncode == 0, "exit %d on %s" % (run.returncode, os.path.basename(icd)))
        if validate:
            errors = [l for l in (run.stdout + run.stderr).splitlines() if "Validation Error" in l]
            line("validate", not errors, "%d validation errors" % len(errors) if errors else "no validation errors")
            for text in errors[:5]:
                print("  " + text[:300])
        else:
            print("check_mvfg validate skip  no Khronos validation layer installed")
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print("check_mvfg %s" % ("FAIL" if failed else "ok"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
