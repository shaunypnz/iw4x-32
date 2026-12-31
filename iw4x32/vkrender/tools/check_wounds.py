#!/usr/bin/env python3
"""
check_wounds.py - the bullet wounds' pass, checked without a GPU or a window.

    python3 iw4x32/vkrender/tools/check_wounds.py [--picture FILE.ppm]

IW4x-32. One line per gate, exit 0 when all are ok:

  spv       src/post/wounds_spv.h is what the GLSL compiles to now (gen_wound_shaders.py --check)
  warnings  src/post/wounds_vk.c builds with -Wall -Wextra -Werror (the DLL build is /W4 /WX)
  probe     tools/wounds_probe.c paints a test body on lavapipe and measures the pixels - its own gates follow
  validate  with the Khronos validation layer installed, the run printed no validation error

Headless by design: lavapipe is a CPU Vulkan device, nothing opens a window. --picture keeps what it drew.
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
PASS_C = os.path.join(VKRENDER, "src", "post", "wounds_vk.c")
PROBE_C = os.path.join(HERE, "wounds_probe.c")

failed = 0


def line(name, ok, msg):
    global failed
    print("check_wounds %-8s %s  %s" % (name, "ok" if ok else "FAIL", msg))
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
    picture = [os.path.abspath(sys.argv[2])] if len(sys.argv) == 3 and sys.argv[1] == "--picture" else []
    gen = subprocess.run([sys.executable, os.path.join(HERE, "gen_wound_shaders.py"), "--check"],
                         capture_output=True, text=True)
    line("spv", gen.returncode == 0, (gen.stdout + gen.stderr).strip().splitlines()[-1] if (gen.stdout + gen.stderr).strip() else "no output")

    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        line("warnings", False, "no C compiler")
        return 1
    work = tempfile.mkdtemp(prefix="iw4x32-wounds-check-")
    try:
        obj = os.path.join(work, "wounds_vk.o")
        build = subprocess.run([cc, "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror", "-I" + INCLUDE, "-c", PASS_C,
                                "-o", obj], capture_output=True, text=True)
        line("warnings", build.returncode == 0,
             "wounds_vk.c clean" if build.returncode == 0 else (build.stderr.strip().splitlines() or ["?"])[0])
        if build.returncode != 0:
            return 1

        exe = os.path.join(work, "wounds_probe")
        build = subprocess.run([cc, "-std=c99", "-O2", "-I" + INCLUDE, PROBE_C, obj, "-o", exe,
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
        run = subprocess.run([exe] + picture, capture_output=True, text=True, env=env, timeout=600)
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
            print("check_wounds validate skip  no Khronos validation layer installed")
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print("check_wounds %s" % ("FAIL" if failed else "ok"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
