#!/usr/bin/env python3
"""Builds T48 + One ROM as a P4 Launcher app:  launcher/build.py  ->  <work>/build/t48/t48.papp (+ icon.png)

The burner's own sources (src/app, src/core, third_party/minipro, onerom-ffi) are built as they are; only
launcher/ is new: the app's entry and main loop, its USB on the launcher's USB host interface (Tabulous5's
launcher patch 6), its keyboard from the launcher's, and shims for the Arduino and ESP-IDF calls the burner
makes (launcher/shim). Borrowed, not copied:
  m5compat and its M5GFX   Tabulous5's launcher branch (TABULOUS5_DIR, default ~/Developer/tabulous5)
  mtkit (keys, gamepad)    the Multitool's launcher branch (MULTITOOL_DIR, default ~/Developer/tab5-multitool-launcher)
  the SDK                  P4 Launcher's clone in the work folder (TAB5_LAUNCHER_WORK, default ~/Developer/p4-launcher-test)
Wants ESP-IDF 5.5's environment (its RISC-V compiler), Python with pyelftools, and rustup with the
riscv32imafc-unknown-none-elf target for onerom-ffi.
"""
import glob, os, re, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)                                   # this repository
T5 = os.path.expanduser(os.environ.get("TABULOUS5_DIR", "~/Developer/tabulous5"))
MT = os.path.expanduser(os.environ.get("MULTITOOL_DIR", "~/Developer/tab5-multitool-launcher"))
WORK = os.path.expanduser(os.environ.get("TAB5_LAUNCHER_WORK", "~/Developer/p4-launcher-test"))
GFX = os.path.join(T5, ".pio", "libdeps", "tab5", "M5GFX", "src")
M5C = os.path.join(T5, "launcher", "ports", "m5compat")
KIT = os.path.join(MT, "launcher", "kit")
OUT = os.path.join(WORK, "build", "t48")
sys.path.insert(0, os.path.join(WORK, "ESP32_P4_Launcher", "papp-sdk", "tools"))
import papp_build  # noqa: E402

# The firmware's files that the launcher build replaces (launcher/app has their stand-ins) or does without.
NOT_HERE = {"main.cpp", "burner.cpp", "keyboard.cpp", "console.cpp", "web.cpp", "wifi_screen.cpp", "sdcard.cpp"}
MINIPRO_NOT = {"main.c", "usb_nix.c", "usb_win.c"}
CXX = ["-std=gnu++17", "-include", "cstdint", "-include", "cmath", "-D_Static_assert=static_assert", "-fno-exceptions",
       "-fno-rtti", "-fno-threadsafe-statics"]
LGFX = ["LGFXBase", "LGFX_Sprite", "lgfx_fonts", "LGFX_Button", "panel/Panel_Device", "misc/pixelcopy",
        "misc/common_function", "misc/SpriteBuffer", "misc/DividedFrameBuffer"]
UTIL = ["lgfx_miniz", "lgfx_pngle", "lgfx_qoi", "lgfx_qrcode", "lgfx_tjpgd"]
DEFS = ["-O2", "-w", "-D__linux__", "-DLGFX_LINUX_FB", "-DM5COMPAT_TOUCH_EVENTS", '-DM5COMPAT_PREFS_DIR="/sd/burner/prefs"',
        "-DT48_LAUNCHER", '-DBURNER_HOME_LABEL="Exit"', "-DM5GFX=m5::Display_Class", '-DBURNER_SD="/sd"', '-DSHARE_INSTDIR="/sd/burner/sel"']
RUST_TARGET = "riscv32imafc-unknown-none-elf"


def onerom_ffi():
    """onerom-ffi built for the P4, without compiler_builtins' soft-float C helpers (libgcc has them all, and ld
    will not mix soft-float objects with the rest), as tools/build_onerom.py does for the firmware."""
    target_dir = os.path.join(WORK, "build", "t48-cargo")
    cargo = os.path.expanduser("~/.cargo/bin/cargo")
    subprocess.check_call([cargo if os.path.exists(cargo) else "cargo", "build", "--release", "--target", RUST_TARGET,
                           "--target-dir", target_dir], cwd=os.path.join(ROOT, "onerom-ffi"))
    src = os.path.join(target_dir, RUST_TARGET, "release", "libonerom_ffi.a")
    out = os.path.join(OUT, "libonerom_ffi.a")
    if not os.path.isfile(out) or os.path.getmtime(out) < os.path.getmtime(src):
        os.makedirs(OUT, exist_ok=True)
        shutil.copyfile(src, out)
        readelf = papp_build.find_tool("riscv32-esp-elf-readelf")
        info = subprocess.run([readelf, "-h", out], capture_output=True, text=True).stdout
        soft, member = [], None
        for line in info.splitlines():
            if line.startswith("File: ") and "(" in line:
                member = line[line.rindex("(") + 1:-1]
            elif "Flags:" in line and "soft-float" in line and member:
                soft.append(member)
        if soft:
            subprocess.check_call([papp_build.find_tool("riscv32-esp-elf-ar"), "d", out] + soft)
    return out


def japanese_font():
    """lgfx_fonts.cpp names M5GFX's Japanese Gothic fonts; compiled once (28 MB of source), as the Multitool's
    build does, and dropped again by --gc-sections since nothing here draws with them."""
    out = os.path.join(WORK, "build", "mt-common", "lgfx_font_japan.o")
    src = os.path.join(GFX, "lgfx", "Fonts", "IPA", "lgfx_font_japan.c")
    if not os.path.isfile(out) or os.path.getmtime(out) < os.path.getmtime(src):
        os.makedirs(os.path.dirname(out), exist_ok=True)
        subprocess.check_call([papp_build.find_tool("riscv32-esp-elf-gcc")] + papp_build.CFLAGS + ["-w", "-c", src, "-o", out])
    return out


def font_stubs():
    """The other CJK fonts lgfx_fonts.cpp names: one byte each (90 MB of source nobody here draws with)."""
    stubs = os.path.join(WORK, "build", "mt-common", "font_stubs.c")
    if not os.path.isfile(stubs):
        os.makedirs(os.path.dirname(stubs), exist_ok=True)
        names = sorted(set(re.findall(r"\b(lgfx_efont_[a-z]+_\d+(?:_b|_bi|_i)?)\b",
                                      open(os.path.join(GFX, "lgfx", "v1", "lgfx_fonts.cpp")).read())))
        open(stubs, "w").write("".join("const unsigned char %s[1] = {0};\n" % n for n in names))
    return stubs


def build():
    app = os.path.join(ROOT, "src", "app")
    srcs = sorted(glob.glob(os.path.join(HERE, "app", "*.cpp"))) + [os.path.join(HERE, "shim", "shim.cpp")]
    srcs += sorted(f for f in glob.glob(os.path.join(app, "*.cpp")) if os.path.basename(f) not in NOT_HERE)
    srcs += sorted(glob.glob(os.path.join(ROOT, "src", "espflash", "*.cpp")))       # the ESP flasher's protocol code
    srcs += [os.path.join(ROOT, "src", "core", f) for f in ("minipro_main.c", "posix_stubs.c")]
    srcs += sorted(f for f in glob.glob(os.path.join(ROOT, "third_party", "minipro", "src", "*.c"))
                   if os.path.basename(f) not in MINIPRO_NOT)
    srcs += [os.path.join(KIT, "mtkit.cpp"), os.path.join(MT, "src", "t5m", "hid_usage.cpp"),
             os.path.join(M5C, "m5compat.cpp"), os.path.join(M5C, "m5sound.cpp"),
             os.path.join(WORK, "ESP32_P4_Launcher", "apps", "common", "odroid", "cxx_papp.c")]
    srcs += [os.path.join(GFX, "lgfx", "v1", f + ".cpp") for f in LGFX]
    srcs += [os.path.join(GFX, "lgfx", "utility", f + ".c") for f in UTIL]
    srcs.append(font_stubs())
    includes = [os.path.join(HERE, "shim", "include"), os.path.join(KIT, "include"), KIT, os.path.join(M5C, "include"),
                GFX, os.path.join(MT, "src"), app, os.path.join(ROOT, "include"), os.path.join(ROOT, "src", "core")]
    papp_build.build("t48", srcs, includes=includes, libc=True, out_dir=OUT, version_dir=HERE,
                     icon_dir=os.path.join(HERE, "icon"), extra_cflags=DEFS,
                     per_file_cflags={s: CXX for s in srcs if s.endswith(".cpp")},
                     extra_ldflags=[japanese_font()], extra_libs=[onerom_ffi(), "-lstdc++", "-lsupc++"])


if __name__ == "__main__":
    build()
