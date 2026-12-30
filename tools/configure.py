#!/usr/bin/env python3
"""Writes <cache>/build/<config>/build.ninja for Meok (design 7.1, 7.4, 7.6).

    python3 -I tools/configure.py debug|release

Object files, libraries and the linked binaries live on the Linux file system under
$MEOK_CACHE/build/<config>/ (default ~/.cache/meok); tools/build.sh copies the finished binaries to
build/out/<config>/ on NTFS. Inputs are globbed and sorted, so the file is byte-identical for identical inputs; it is
rewritten only when its content changes (an unchanged mtime keeps ninja quiet).

Also writes <builddir>/gen/meok_version.h from VERSION and checks that app/res/app.manifest carries the same version.

Configurations
  release  -O2, Control Flow Guard on (decisions/0001), stripped, links the CFG build of MuPDF (mupdf-release-cfg)
  debug    -O1 -g -DMK_DEBUG, not stripped, no CFG; MuPDF has no debug build, so it links the same mupdf-release-cfg libs

Targets (default: all of these)
  Meok.exe          GUI subsystem; `--cli ...` runs the command line (design 4.1)
  meok-cli.exe      the same objects linked for the console subsystem (stub decision, docs/build-notes.md)
  meokdev.dll       core library plus the command line, one export; used by the development test host
  meok-devhost.exe  tiny console exe that loads meokdev.dll and stays the same from build to build (cli/devhost.c)
  meok-stub.exe     the console forwarder (cli/stub.c) that the installer and the portable zip ship as meok-cli.exe (decision 0017); built every time since WP-3.2

Each binary is linked in the build directory, checked by tools/check_imports.sh (N1; <name>.imports holds the result) and
only then copied to build/out/<config>/ (an unchanged copy is not rewritten).
"""
import calendar
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.dirname(HERE)
HOME = os.path.expanduser("~")
CACHE = os.environ.get("MEOK_CACHE", os.path.join(HOME, ".cache", "meok"))
TC = os.environ.get("MEOK_TOOLCHAIN", os.path.join(HOME, ".local", "share", "meok-toolchain"))
MUPDF_SRC = os.path.join(CACHE, "src", "mupdf-1.28.7")
MUPDF_LIBS = os.environ.get("MEOK_MUPDF_LIBS", os.path.join(CACHE, "build", "mupdf-release-cfg"))
TCBIN = os.path.join(TC, "llvm-mingw", "bin")


def die(msg):
    sys.stderr.write("configure.py: ERROR: %s\n" % msg)
    sys.exit(1)


def read_version():
    kv = {}
    with open(os.path.join(SRC, "VERSION"), encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#") and "=" in line:
                k, v = line.split("=", 1)
                kv[k.strip()] = v.strip()
    m = re.fullmatch(r"(\d+)\.(\d+)\.(\d+)", kv.get("version", ""))
    if not m:
        die("VERSION must contain version=MAJOR.MINOR.PATCH")
    if not re.fullmatch(r"\d{4}-\d{2}-\d{2}", kv.get("date", "")):
        die("VERSION must contain date=YYYY-MM-DD")
    return kv["version"], tuple(int(x) for x in m.groups()), kv["date"]


def write_if_changed(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    try:
        with open(path, encoding="utf-8") as f:
            if f.read() == text:
                return False
    except FileNotFoundError:
        pass
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    return True


def glob_sorted(rel_dir, ext):
    d = os.path.join(SRC, rel_dir)
    if not os.path.isdir(d):
        return []
    return [rel_dir + "/" + n for n in sorted(os.listdir(d)) if n.endswith(ext)]


def main():
    if len(sys.argv) != 2 or sys.argv[1] not in ("debug", "release"):
        die("usage: configure.py debug|release")
    cfg = sys.argv[1]
    release = cfg == "release"
    # A git worktree (".git" is a file there, a directory in the main tree) gets its own build directory, so work
    # packages running in parallel worktrees never share ninja state; the MuPDF headers and libs stay shared.
    tree_tag = "-wt-" + os.path.basename(SRC) if os.path.isfile(os.path.join(SRC, ".git")) else ""
    builddir = os.path.join(CACHE, "build", cfg + tree_tag)
    outdir = os.path.join(SRC, "build", "out", cfg)

    for tool in ("x86_64-w64-mingw32-clang", "x86_64-w64-mingw32-clang++", "llvm-ar", "llvm-windres"):
        if not os.path.exists(os.path.join(TCBIN, tool)):
            die("%s not found in %s; run tools/bootstrap.sh" % (tool, TCBIN))
    for lib in ("libmupdf.a", "libmupdf-third.a"):
        if not os.path.exists(os.path.join(MUPDF_LIBS, lib)):
            die("%s missing; build it with: MEOK_XCFLAGS_EXTRA=-mguard=cf MEOK_OUT_TAG=-cfg tools/build_mupdf.sh release"
                % os.path.join(MUPDF_LIBS, lib))
    if not os.path.isdir(os.path.join(MUPDF_SRC, "include", "mupdf")):
        die("MuPDF headers not found under %s; run tools/build_mupdf.sh" % MUPDF_SRC)

    # ---------------------------------------------------------------- version header and manifest consistency
    ver, (major, minor, patch), date = read_version()
    gen_dir = os.path.join(builddir, "gen")
    write_if_changed(os.path.join(gen_dir, "meok_version.h"),
                     "/* generated by tools/configure.py from VERSION; do not edit */\n"
                     "#define MK_VERSION_STR \"%s\"\n#define MK_VERSION_MAJOR %d\n#define MK_VERSION_MINOR %d\n"
                     "#define MK_VERSION_PATCH %d\n#define MK_VERSION_RC %d,%d,%d,0\n#define MK_VERSION_RC_STR \"%s.0\"\n"
                     % (ver, major, minor, patch, major, minor, patch, ver))
    with open(os.path.join(SRC, "app", "res", "app.manifest"), encoding="utf-8") as f:
        m = re.search(r'<assemblyIdentity type="win32" name="Meok" version="([^"]+)"', f.read())
    if not m or m.group(1) != ver + ".0":
        die("app/res/app.manifest assemblyIdentity version is %r but VERSION says %s.0 (7.5 keeps the manifest literal; edit it)"
            % (m.group(1) if m else None, ver))
    epoch = calendar.timegm(time.strptime(date, "%Y-%m-%d"))

    # ---------------------------------------------------------------- flags (design 7.4)
    cc = os.path.join(TCBIN, "x86_64-w64-mingw32-clang")
    common = ["-std=c11", "-march=x86-64-v2", "-ffunction-sections", "-fdata-sections", "-fno-ident",
              "-Wall", "-Wextra", "-Wshadow", "-Wstrict-prototypes",
              "-Werror=implicit-function-declaration", "-Werror=return-type", "-Werror",
              "-DUNICODE", "-D_UNICODE", "-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX", "-D_WIN32_WINNT=0x0A00",
              "-fstack-protector-strong", "-ffile-prefix-map=%s=." % SRC]
    # WP-3.2 (the flag matrix, docs/build-notes.md): the optimisation level of the project's own code by group, release only. The window shell (app/src) is -Os: it
    # waits for the operating system, and its code is 113 KB smaller; the core (core/src) stays -O2, because B12 (text extraction and the PII scan) and B19 (apply, save,
    # verify) run in it and -Os cost 3 to 9% there. Link-time optimisation was tried and is not used: it made Meok.exe 0.1 to 0.9 MB larger and the link 20 to 33 s.
    opt_shell = "-Os"
    opt_core = "-O2"
    if release:
        cflags = ["-O2", "-DNDEBUG", "-mguard=cf"] + common
        # WP-2.4, decision 0011: --no-guard-longjmp. lld's default for --guard-cf is a table of valid longjmp targets; clang records only the setjmp
        # calls it can see by name, and MuPDF's fz_try (a setjmp through a pointer the optimiser kept in a register) is missed in places such as
        # pdf_cache_object. The first throw there, on a damaged file, then ended the process (0xC0000409) instead of reporting an error.
        ldflags = ["-static", "-municode", "-Wl,--gc-sections", "-Wl,--no-insert-timestamp", "-Wl,--dynamicbase",
                   "-Wl,--nxcompat", "-Wl,--high-entropy-va", "-Wl,-s", "-mguard=cf", "-Wl,--guard-cf", "-Wl,--no-guard-longjmp"]
    else:
        cflags = ["-O1", "-g", "-DMK_DEBUG"] + common
        ldflags = ["-static", "-municode", "-Wl,--gc-sections", "-Wl,--no-insert-timestamp", "-Wl,--dynamicbase",
                   "-Wl,--nxcompat", "-Wl,--high-entropy-va"]
    cflags += ['-DMK_BUILD_CONFIG=\\"%s\\"' % cfg]
    if release:
        ldflags += ["-Wl,--icf=safe"]       # WP-3.2: lld folds functions that are byte for byte the same and whose address nobody compares (the compiler's address-significance table): -41 KB
    if not release:
        opt_shell = opt_core = "-O1"

    levels = ("-O1", "-O2", "-Os", "-Oz", "-O3")

    def with_opt(opt):
        """The cflags with their optimisation level replaced, for a per-edge `cflags` of ninja; None when the group has the default level."""
        if opt == [f for f in cflags if f in levels][0]:
            return None
        return " ".join(opt if f in levels else f for f in cflags)

    # 1.1: the engine that reads scans (Tesseract, in libmupdf-third.a) is C++; one file of ours talks to it (core/src/mk_tess.cpp). Its trained data (third_party/tessdata) is assembled into
    # mk_ocr_read.o with .incbin, which -I finds.
    c_only = ("-std=c11", "-Wstrict-prototypes", "-Werror=implicit-function-declaration")

    def as_cxx(flags):
        return ["-std=c++17"] + [f for f in flags if f not in c_only]
    tessdata = os.path.join(SRC, "third_party", "tessdata")
    traineddata = os.path.join(tessdata, "hangul-lstm.traineddata")
    if not os.path.isfile(traineddata):
        die("%s is missing" % traineddata)
    incs = ["-I%s/core/include" % SRC, "-I%s/core/src" % SRC, "-I%s" % gen_dir, "-isystem", "%s/include" % MUPDF_SRC,
            "-isystem", "%s/thirdparty/tesseract/include" % MUPDF_SRC, "-isystem", "%s/scripts/tesseract" % MUPDF_SRC,
            "-isystem", "%s/thirdparty/zlib" % MUPDF_SRC]
    syslibs = ["-luser32", "-lgdi32", "-lcomctl32", "-lcomdlg32", "-lshell32", "-lshlwapi", "-limm32", "-lole32", "-luuid",
               "-ldwmapi", "-luxtheme", "-lmsimg32", "-ladvapi32", "-lpsapi", "-lbcrypt"]
    mupdf = ["-L%s" % MUPDF_LIBS, "-lmupdf", "-lmupdf-third", "-lm"]

    # The development host must keep the same bytes whatever else changes (cli/devhost.c says why).
    # Its flags are therefore fixed and independent of the configuration and
    # of VERSION; changing this block, cli/devhost.c or the toolchain changes its hash.
    dev_cflags = ["-std=c11", "-Os", "-march=x86-64-v2", "-ffunction-sections", "-fdata-sections", "-fno-ident",
                  "-Wall", "-Wextra", "-Werror", "-DUNICODE", "-D_UNICODE", "-DWIN32_LEAN_AND_MEAN", "-D_WIN32_WINNT=0x0A00",
                  "-fstack-protector-strong", "-mguard=cf", "-ffile-prefix-map=%s=." % SRC]
    dev_ldflags = ["-static", "-municode", "-Wl,--gc-sections", "-Wl,--no-insert-timestamp", "-Wl,--dynamicbase",
                   "-Wl,--nxcompat", "-Wl,--high-entropy-va", "-Wl,-s", "-mguard=cf", "-Wl,--guard-cf", "-Wl,--subsystem,console"]

    def obj(rel):
        return "obj/" + os.path.splitext(rel)[0] + ".o"

    n = []
    w = n.append
    w("# generated by tools/configure.py %s; do not edit" % cfg)
    w("ninja_required_version = 1.10")
    w("builddir = %s" % builddir)
    w("cc = %s" % cc)
    w("cxx = %s++" % cc)
    w("ar = %s/llvm-ar" % TCBIN)
    w("windres = %s/llvm-windres" % TCBIN)
    w("cflags = %s" % " ".join(cflags))
    w("cxxflags = %s" % " ".join(as_cxx(cflags)))
    w("incs = %s" % " ".join(incs))
    w("ldflags = %s" % " ".join(ldflags))
    w("syslibs = %s" % " ".join(syslibs))
    w("mupdf = %s" % " ".join(mupdf))
    w("")
    w("rule cc")
    w("  command = $cc $cflags $incs $extra -MD -MF $out.d -c $in -o $out")
    w("  depfile = $out.d")
    w("  deps = gcc")
    w("  description = CC $in")
    w("rule cxx")
    w("  command = $cxx $cxxflags $incs $extra -MD -MF $out.d -c $in -o $out")
    w("  depfile = $out.d")
    w("  deps = gcc")
    w("  description = CXX $in")
    w("rule ar")
    w("  command = rm -f $out && $ar rcsD $out $in")
    w("  description = AR $out")
    w("rule rc")
    w("  command = $windres -I %s/gen -I %s/app/res --target=pe-x86-64 -i $in -o $out" % (builddir, SRC))
    w("  description = RC $in")
    w("rule link")
    w("  command = $cc $in -o $out $ldflags $extra $mupdf $syslibs")
    w("  description = LINK $out")
    w("rule linkxx")                        # a program that holds the engine: the C++ library comes with it
    w("  command = $cxx $in -o $out $ldflags $extra $mupdf $syslibs")
    w("  description = LINK $out")
    # N1 gate: runs only when the binary or the checker changed. Output is kept only on success.
    w("rule check")
    w("  command = %s/tools/check_imports.sh $in > $out.tmp || { cat $out.tmp; rm -f $out.tmp; exit 1; }; mv $out.tmp $out" % SRC)
    w("  description = CHECK $in")
    # Copy to NTFS (design 7.1) unless the bytes are already there; restat so an unchanged copy is not redone forever.
    w("rule install")
    w("  command = mkdir -p $$(dirname $out) && { cmp -s $in $out || cp -f $in $out; }")
    w("  description = INSTALL $out")
    w("  restat = 1")
    w("")

    core_all = glob_sorted("core/src", ".c")
    if not core_all:
        die("no sources in core/src")
    # WP-3.2 (C103): the in-process unit tests (mk_selftest.c and every mk_test_*.c) are linked into meokdev.dll only. Meok.exe and
    # meok-cli.exe get mk_selftest_none.c (in libmeokcore.a) instead, where `selftest` points to the development host.
    test_src = [s_ for s_ in core_all if os.path.basename(s_).startswith("mk_test_") or os.path.basename(s_) == "mk_selftest.c"]
    core_src = [s_ for s_ in core_all if s_ not in test_src]
    core_objs = []
    core_cf = with_opt(opt_core)
    for s in core_src:
        data = " " + traineddata if os.path.basename(s) == "mk_ocr_read.c" else ""
        w("build %s: cc %s/%s | gen/meok_version.h%s" % (obj(s), SRC, s, data))
        if core_cf:
            w("  cflags = %s" % core_cf)
        if data:
            w("  extra = -I%s" % tessdata)
        core_objs.append(obj(s))
    for s in glob_sorted("core/src", ".cpp"):
        w("build %s: cxx %s/%s | gen/meok_version.h" % (obj(s), SRC, s))
        core_objs.append(obj(s))
    w("build libmeokcore.a: ar %s" % " ".join(core_objs))
    for s in test_src:
        w("build %s: cc %s/%s | gen/meok_version.h" % (obj(s), SRC, s))
        if core_cf:
            w("  cflags = %s" % core_cf)
    test_objs = " ".join(obj(s_) for s_ in test_src)
    w("")

    # WP-1.13: the shell is several files; every app/src/*.c is compiled once and linked into Meok.exe and meok-cli.exe. The
    # development DLL takes all of them except main.c (which holds wmain), so `meok-devhost.exe --ui` runs the same shell.
    app_src = glob_sorted("app/src", ".c")
    shell_cf = with_opt(opt_shell)
    for s_ in app_src:
        w("build %s: cc %s/%s | gen/meok_version.h" % (obj(s_), SRC, s_))
        if shell_cf:
            w("  cflags = %s" % shell_cf)
    w("build obj/app/res/app.o: rc %s/app/res/app.rc | %s/app/res/app.manifest %s/app/res/meok.ico gen/meok_version.h" % (SRC, SRC, SRC))
    app_in = "%s obj/app/res/app.o libmeokcore.a" % " ".join(obj(s_) for s_ in app_src)
    dev_app_objs = " ".join(obj(s_) for s_ in app_src if not s_.endswith("/main.c"))
    # The MuPDF archives are implicit inputs: rebuilding MuPDF (other flags, decision 0004) must relink every binary
    # that contains it; without this, ninja kept the old engine and the build reported success.
    mupdf_deps = " | %s %s" % (os.path.join(MUPDF_LIBS, "libmupdf.a"), os.path.join(MUPDF_LIBS, "libmupdf-third.a"))
    app_in += mupdf_deps
    w("build Meok.exe: linkxx %s" % app_in)
    w("  extra = -Wl,--subsystem,windows")
    w("build meok-cli.exe: linkxx %s" % app_in)
    w("  extra = -Wl,--subsystem,console")
    w("")

    w("build %s: cc %s/cli/devhost.c" % ("obj/dev/devhost.o", SRC))
    w("  cflags = %s" % " ".join(dev_cflags))
    w("  incs =")
    w("build meok-devhost.exe: link obj/dev/devhost.o")
    w("  ldflags = %s" % " ".join(dev_ldflags))
    w("  mupdf =")
    w("  syslibs =")
    # the test objects come before libmeokcore.a: their mk_cmd_selftest wins over the one in mk_selftest_none.o, which is then never pulled in
    w("build meokdev.dll: linkxx %s/cli/meokdev.def %s %s libmeokcore.a%s" % (SRC, dev_app_objs, test_objs, mupdf_deps))
    w("  extra = -shared")
    w("")

    w("build %s: cc %s/cli/stub.c" % ("obj/cli/stub.o", SRC))
    w("  cflags = %s" % " ".join(dev_cflags))
    w("  incs =")
    w("build meok-stub.exe: link obj/cli/stub.o")
    w("  ldflags = %s -Wl,--subsystem,console" % " ".join(x for x in dev_ldflags if not x.startswith("-Wl,--subsystem")))
    w("  mupdf =")
    w("  syslibs =")
    w("")
    # WP-2.4: the test helper that holds a file open as another process would (tests only; it is not shipped)
    w("build %s: cc %s/tools/lockhold.c" % ("obj/tools/lockhold.o", SRC))
    w("  cflags = %s" % " ".join(dev_cflags))
    w("  incs =")
    w("build lockhold.exe: link obj/tools/lockhold.o")
    w("  ldflags = %s -Wl,--subsystem,console" % " ".join(x for x in dev_ldflags if not x.startswith("-Wl,--subsystem")))
    w("  mupdf =")
    w("  syslibs =")
    w("")
    # WP-4.1: the test helper that stands in for SumatraPDF (tests only; it is not shipped): it writes its command line to a file and exits
    w("build %s: cc %s/tools/fakeviewer.c" % ("obj/tools/fakeviewer.o", SRC))
    w("  cflags = %s" % " ".join(dev_cflags))
    w("  incs =")
    w("build fakeviewer.exe: link obj/tools/fakeviewer.o")
    w("  ldflags = %s -Wl,--subsystem,windows" % " ".join(x for x in dev_ldflags if not x.startswith("-Wl,--subsystem")))
    w("  mupdf =")
    w("  syslibs =")
    w("")
    for exe in ("Meok.exe", "meok-cli.exe", "meokdev.dll", "meok-devhost.exe", "meok-stub.exe", "lockhold.exe", "fakeviewer.exe"):
        w("build %s.imports: check %s | %s/tools/check_imports.sh" % (exe, exe, SRC))
        w("build %s/%s: install %s | %s.imports" % (outdir, exe, exe, exe))
    w("")
    w("default %s" % " ".join("%s/%s" % (outdir, e) for e in ("Meok.exe", "meok-cli.exe", "meokdev.dll", "meok-devhost.exe", "meok-stub.exe")))
    w("")

    changed = write_if_changed(os.path.join(builddir, "build.ninja"), "\n".join(n) + "\n")
    # tell build.sh what to run and what to export
    sys.stdout.write("builddir=%s\noutdir=%s\nepoch=%d\nchanged=%d\n" % (builddir, outdir, epoch, 1 if changed else 0))


if __name__ == "__main__":
    main()
