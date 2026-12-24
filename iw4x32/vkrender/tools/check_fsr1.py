#!/usr/bin/env python3
"""
check_fsr1.py - the FSR 1 Vulkan pass, checked without a GPU or a window.

    python3 iw4x32/vkrender/tools/check_fsr1.py

IW4x-32.

Run from the worktree (the FFX headers are the client's tracked UpscaleShaders/, found from this script's
path as called - see gen_fsr1_shaders.py). One line per gate, exit 0 when all are ok:

  spv       src/post/fsr1_spv.h is what the GLSL compiles to now (gen_fsr1_shaders.py --check)
  warnings  src/post/fsr1_vk.c builds with -Wall -Wextra -Werror (the DLL build is /W4 /WX)
  probe     tools/fsr1_probe.c runs the pass on lavapipe and measures the pixels - its own gates follow
  validate  with the Khronos validation layer installed, the run printed no validation error

Headless by design: lavapipe is a CPU Vulkan device, nothing opens a window (AGENTS.md: nothing graphical
on this VM). The probe's numbers are FSR 1's arithmetic on a conformant implementation; the GPU box's RX 570
is still the place to look at a frame.
"""
import glob
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
VKRENDER = os.path.dirname(HERE)
REPO = os.path.dirname(os.path.dirname(VKRENDER))
FFX = os.path.join(REPO, "src", "Components", "Modules", "UpscaleShaders")
INCLUDE = os.path.join(VKRENDER, "include")
FSR1_C = os.path.join(VKRENDER, "src", "post", "fsr1_vk.c")
PROBE_C = os.path.join(HERE, "fsr1_probe.c")

failed = 0


def line(name, ok, msg):
    global failed
    print("check_fsr1 %-8s %s  %s" % (name, "ok" if ok else "FAIL", msg))
    if not ok:
        failed += 1


def lavapipe_icd():
    for root in ("/usr/share/vulkan/icd.d", "/etc/vulkan/icd.d", "/usr/local/share/vulkan/icd.d"):
        for path in sorted(glob.glob(os.path.join(root, "lvp_icd*.json"))):
            return path
    return None


def has_validation():
    for root in ("/usr/share/vulkan/explicit_layer.d", "/etc/vulkan/explicit_layer.d",
                 "/usr/local/share/vulkan/explicit_layer.d"):
        if glob.glob(os.path.join(root, "*khronos_validation*.json")):
            return True
    return False


def main():
    gen = subprocess.run([sys.executable, os.path.join(HERE, "gen_fsr1_shaders.py"), "--check"],
                         capture_output=True, text=True)
    line("spv", gen.returncode == 0, (gen.stdout + gen.stderr).strip().splitlines()[-1] if (gen.stdout + gen.stderr).strip() else "no output")

    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        line("warnings", False, "no C compiler")
        return 1
    work = tempfile.mkdtemp(prefix="iw4x32-fsr1-check-")
    try:
        obj = os.path.join(work, "fsr1_vk.o")
        build = subprocess.run([cc, "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror", "-I" + INCLUDE, "-c", FSR1_C,
                                "-o", obj], capture_output=True, text=True)
        line("warnings", build.returncode == 0,
             "fsr1_vk.c clean" if build.returncode == 0 else (build.stderr.strip().splitlines() or ["?"])[0])
        if build.returncode != 0:
            return 1

        exe = os.path.join(work, "fsr1_probe")
        build = subprocess.run([cc, "-std=c99", "-O2", "-I" + INCLUDE, "-I" + FFX, PROBE_C, obj, "-o", exe,
                                "-ldl", "-lm"], capture_output=True, text=True)
        if build.returncode != 0:
            line("probe", False, "does not build: " + (build.stderr.strip().splitlines() or ["?"])[0])
            return 1

        env = dict(os.environ)
        icd = lavapipe_icd()
        if not icd:
            line("probe", False, "no lavapipe ICD (mesa-vulkan-drivers) to run on")
            return 1
        env["VK_ICD_FILENAMES"] = icd
        env["VK_DRIVER_FILES"] = icd
        validate = has_validation()
        if validate:
            env["VK_INSTANCE_LAYERS"] = "VK_LAYER_KHRONOS_validation"
        run = subprocess.run([exe], capture_output=True, text=True, env=env, timeout=600)
        out = run.stdout + run.stderr
        for text in run.stdout.strip().splitlines():
            print("  " + text)
        line("probe", run.returncode == 0, "exit %d on %s" % (run.returncode, os.path.basename(icd)))
        if validate:
            errors = [l for l in out.splitlines() if "Validation Error" in l]
            line("validate", not errors, "%d validation errors" % len(errors) if errors else "no validation errors")
            for text in errors[:5]:
                print("  " + text[:300])
        else:
            print("check_fsr1 validate skip  no Khronos validation layer installed")
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print("check_fsr1 %s" % ("FAIL" if failed else "ok"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
