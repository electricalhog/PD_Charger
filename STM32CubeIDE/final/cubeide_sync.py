#!/usr/bin/env python3
"""cubeide_sync.py: write the STM32CubeIDE build configurations (.cproject) from the CMake presets.

The CMake presets are the build of record (bench tools, `bu flash`). The .ioc's toolchain is CMake, so CubeMX
never touches .cproject: it is a hand-kept mirror and drifts (2026-12-12: old linker script without the CCM
SRAM section, no per-file -O2, none of the preset options). This script makes it a generated mirror instead.

For each preset in CONFIGS it configures CMake into a scratch directory, reads compile_commands.json and the
link line, and writes one CubeIDE configuration of the same name:
  defines, include paths, -O / -g level     from the application sources' compile line
  per-file flags (-O2 -fno-math-errno ...)  as file-level overrides on exactly the files CMake gives them to
  sources                                   every .c/.s under the source folders that CMake doesn't compile
                                            is excluded (the BATTERY_LOAD / PD_VBUS_PATH_CHARGER source sets)
  linker script, libraries                  from the link line
  compiler                                  the directory of the gcc CMake found, prepended to PATH for each
                                            configuration (.settings/org.eclipse.cdt.core.prefs), so CubeIDE
                                            builds with the bench's compiler (14.2), not its bundled 13.3

    python3 cubeide_sync.py            # rewrite .cproject, .settings/org.eclipse.cdt.core.prefs, the .launch files
    python3 cubeide_sync.py --check    # exit 1 if .cproject is out of date (no write)

Run it after any change to CMakeLists.txt, CMakePresets.json or the source list; then Project > Clean in CubeIDE.
CubeIDE's managed build compiles every file with one define set; CMake adds PD_VBUS_PATH_CHARGER only to the
application target, not to the HAL/middleware libraries. No library source reads it: every object of all four
configurations was compared with CMake's (code, data and relocations, 2026-12-12) and none differed.
"""
import argparse, hashlib, json, os, re, shlex, shutil, subprocess, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
CPROJECT = os.path.join(HERE, ".cproject")
LAUNCH_TEMPLATE = os.path.join(HERE, "final Debug.launch")

# CubeIDE configuration name -> CMake configure preset (same names; Debug keeps CubeIDE's original ids,
# so the existing "final Debug.launch" still points at it).
CONFIGS = ["Debug", "EprPps", "Battery", "Release"]
SOURCE_FOLDERS = ["Core", "Drivers", "Middlewares", "USBPD", "TCPP", "Utilities"]
SRC_EXT = (".c", ".s", ".S", ".cpp")
# CMake builds the root startup file; CubeIDE's source folders hold the identical Core/Startup copy.
STARTUP_ALIAS = {"startup_stm32g474xx.s": "Core/Startup/startup_stm32g474xx.s"}
APP_REFERENCE = "Core/Src/main.c"      # its compile line gives the configuration-wide flags

P = "com.st.stm32cube.ide.mcu.gnu.managedbuild"
CC_TOOL = P + ".tool.c.compiler"
OPT_VALUE = {"-O0": "o0", "-O1": "o1", "-O2": "o2", "-O3": "o3", "-Os": "os", "-Og": "og", "-Ofast": "ofast", "-Oz": "oz"}
DBG_VALUE = {"-g0": "g0", "-g1": "g1", "-g": "g", "-g3": "g3"}
# Flags every CubeIDE compile line already has (from the MCU settings and the tool defaults).
IMPLIED = {"-mcpu=cortex-m4", "-mfpu=fpv4-sp-d16", "-mfloat-abi=hard", "-Wall", "-fdata-sections",
           "-ffunction-sections", "-std=gnu11", "-mthumb"}


def run_cmake(preset, bdir):
    subprocess.run(["cmake", "--preset", preset, "-B", bdir], cwd=HERE, check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
    cc = json.load(open(os.path.join(bdir, "compile_commands.json")))
    files, compilers = {}, set()
    for e in cc:
        args, out, skip = shlex.split(e["command"]), [], False
        compilers.add(shutil.which(args[0]) or args[0])
        for a in args[1:]:
            if skip:
                skip = False
                continue
            if a == "-o":
                skip = True
                continue
            if a == "-c" or os.path.abspath(a) == os.path.abspath(e["file"]):
                continue
            out.append(a)
        rel = os.path.relpath(e["file"], HERE)
        files[STARTUP_ALIAS.get(rel, rel)] = out
    ninja = open(os.path.join(bdir, "build.ninja")).read()
    m = re.search(r'-T\s+\\?"?([^"\s\\]+\.ld)', ninja)
    if not m:
        sys.exit(f"{preset}: no linker script on the link line")
    script = os.path.relpath(m.group(1), HERE)
    if len(compilers) != 1:
        sys.exit(f"{preset}: more than one compiler {compilers}")
    return files, script, os.path.dirname(compilers.pop())


def split_flags(flags):
    defs, incs, opt, dbg, other = [], [], None, None, []
    for f in flags:
        if f.startswith("-D"):
            defs.append(f[2:])
        elif f.startswith("-I"):
            incs.append(f[2:])
        elif f in OPT_VALUE:
            opt = f
        elif f in DBG_VALUE:
            dbg = f
        elif f not in IMPLIED:
            other.append(f)
    return dict(defs=sorted(set(defs)), incs=list(dict.fromkeys(incs)), opt=opt, dbg=dbg, other=other)


def describe(preset):
    with tempfile.TemporaryDirectory(prefix="cubeide_sync_") as tmp:
        files, script, tooldir = run_cmake(preset, os.path.join(tmp, preset))
    base = split_flags(files[APP_REFERENCE])
    overrides = {}
    for f, fl in files.items():
        if f.endswith((".s", ".S")):
            continue
        s = split_flags(fl)
        extra_defs = set(s["defs"]) - set(base["defs"])
        if extra_defs:
            sys.exit(f"{preset}: {f} has defines the reference doesn't: {sorted(extra_defs)}")
        if s["opt"] != base["opt"] or s["other"] != base["other"] or s["dbg"] != base["dbg"]:
            overrides[f] = s
    if base["other"]:
        sys.exit(f"{preset}: unhandled configuration-wide flags {base['other']}")
    compiled = set(files)
    present = set()
    for top in SOURCE_FOLDERS:
        for d, _, fs in os.walk(os.path.join(HERE, top)):
            for fn in fs:
                if fn.endswith(SRC_EXT):
                    present.add(os.path.relpath(os.path.join(d, fn), HERE))
    missing = compiled - present
    if missing:
        sys.exit(f"{preset}: CMake compiles files outside the CubeIDE source folders: {sorted(missing)}")
    excluded = sorted(present - compiled)
    incs = ["../" + os.path.relpath(i, HERE) for i in base["incs"]]
    return dict(name=preset, defs=base["defs"], incs=incs, opt=base["opt"], dbg=base["dbg"],
                overrides=overrides, excluded=excluded, script=script, tooldir=tooldir)


# ------------------------------------------------------------------------------------------------ XML
def new_id(name, old):
    if name == "Debug":
        return old
    return str(int(hashlib.sha1(f"{name}:{old}".encode()).hexdigest()[:8], 16) % 2000000000 + 100000000)


def list_option(xml, superclass, values, value_type):
    """Replace the listOptionValue children of the option whose superClass is `superclass`."""
    pat = re.compile(r'(<option [^>]*superClass="' + re.escape(superclass) + r'"[^>]*?)(/>|>.*?</option>)', re.S)
    m = pat.search(xml)
    if not m:
        sys.exit(f"template has no option {superclass}")
    head = m.group(1)
    if 'IS_BUILTIN_EMPTY' not in head:
        head = head.replace("<option ", '<option IS_BUILTIN_EMPTY="false" IS_VALUE_EMPTY="false" ', 1)
    if 'valueType=' not in head:
        head += f' valueType="{value_type}"'
    indent = re.search(r"\n(\t*)" + re.escape(m.group(0)[:20]), xml)
    ind = indent.group(1) if indent else "\t" * 9
    body = "".join(f'\n{ind}\t<listOptionValue builtIn="false" value="{v}"/>' for v in values)
    return xml[:m.start()] + head + ">" + body + f"\n{ind}</option>" + xml[m.end():]


def value_option(xml, superclass, value):
    pat = re.compile(r'(<option [^>]*superClass="' + re.escape(superclass) + r'"[^>]*?)\s*/>')
    m = pat.search(xml)
    if not m:
        sys.exit(f"template has no option {superclass}")
    head = re.sub(r'\s(value|valueType)="[^"]*"', "", m.group(1))
    return xml[:m.start()] + head + f' value="{value}" valueType="enumerated"/>' + xml[m.end():]


def build_config(tmpl, d):
    name = d["name"]
    release = d["opt"] in ("-Os", "-O2", "-O3") and d["dbg"] == "-g0"
    x = tmpl
    if release:
        x = x.replace(P + ".config.exe.debug", P + ".config.exe.release")
        x = x.replace(P + ".toolchain.exe.debug", P + ".toolchain.exe.release")
        x = x.replace("buildType.debug", "buildType.release")
    # ids are <class>.<instance number>: give each configuration its own instance numbers (every place
    # a number appears, so references between elements stay consistent)
    nums = set(re.findall(r'\sid="[^"]*?\.(\d{5,})\.?"', x))
    x = re.sub(r"\.(\d{5,})(?=[.\";])", lambda m: "." + (new_id(name, m.group(1)) if m.group(1) in nums
                                                         else m.group(1)), x)
    x = re.sub(r'name="Debug"', f'name="{name}"', x)
    x = re.sub(r'buildPath="\$\{workspace_loc:/final\}/[^"]*"', f'buildPath="${{workspace_loc:/final}}/{name}"', x)
    # options this script owns: drop any copy first, so it runs the same on a file it (or CubeIDE) wrote
    for owned in (P + ".option.runtimelibrary_c", P + ".tool.c.linker.option.systemcalls",
                  P + ".tool.c.linker.option.otherflags"):
        x = re.sub(r'\s*<option [^>]*superClass="' + re.escape(owned) + r'"[^>]*?(/>|>.*?</option>)', "", x, flags=re.S)
    # -fcyclomatic-complexity is a GNU Tools for STM32 extension: the bench's upstream GCC rejects it
    x = re.sub(r'\s*<option [^>]*superClass="' + CC_TOOL + r'\.option\.cyclomaticcomplexity"[^>]*/>', "", x)
    x = re.sub(r'(<option [^>]*superClass="' + CC_TOOL + r'\.option\.debuglevel"[^>]*/>)',
               lambda m: m.group(1) + f'\n\t\t\t\t\t\t\t\t<option id="{CC_TOOL}.option.cyclomaticcomplexity.'
               f'{new_id(name, "7000002")}" name="Cyclomatic complexity" superClass="{CC_TOOL}.option.cyclomaticcomplexity" '
               f'useByScannerDiscovery="false" value="false" valueType="boolean"/>', x, count=1)
    # C library as CMake has it: headers without --specs=nano.specs (toolchain-level "Runtime library" option,
    # standard C, so no specs on compile lines), newlib-nano at the link (linker other flags), no nosys.specs
    # (syscalls.c provides them).  Nano headers change struct _reent, which FreeRTOS's TCB holds
    # (configUSE_NEWLIB_REENTRANT 1): prvInitialiseNewTask differs, so this matters for an identical image.
    x = re.sub(r'(<option [^>]*superClass="' + P + r'\.option\.target_mcu"[^>]*/>)',
               lambda m: m.group(1) + f'\n\t\t\t\t\t\t\t<option id="{P}.option.runtimelibrary_c.{new_id(name, "7000003")}" '
               f'name="Runtime library" superClass="{P}.option.runtimelibrary_c" useByScannerDiscovery="true" '
               f'value="{P}.option.runtimelibrary_c.value.standard_c" valueType="enumerated"/>', x, count=1)
    lk = P + ".tool.c.linker"
    x = re.sub(r'(<option [^>]*superClass="' + lk + r'\.option\.script"[^>]*/>)',
               lambda m: m.group(1)
               + f'\n\t\t\t\t\t\t\t\t<option id="{lk}.option.systemcalls.{new_id(name, "7000004")}" name="System calls" '
               f'superClass="{lk}.option.systemcalls" value="{lk}.option.systemcalls.value.none" valueType="enumerated"/>'
               + f'\n\t\t\t\t\t\t\t\t<option IS_BUILTIN_EMPTY="false" IS_VALUE_EMPTY="false" '
               f'id="{lk}.option.otherflags.{new_id(name, "7000005")}" name="Other flags" superClass="{lk}.option.otherflags" '
               f'valueType="stringList"><listOptionValue builtIn="false" value="--specs=nano.specs"/></option>', x, count=1)
    # ST's makefile generator lists <file>.cyclo as an output of every compile; without
    # -fcyclomatic-complexity it is never written and make rebuilds everything every time.  Create them.
    x = re.sub(r'\s(pre|post)buildStep(Desc)?="[^"]*"', "", x)
    x = re.sub(r'(<configuration artifactExtension=[^>]*?parent="[^"]*")',
               lambda m: m.group(1) + ' postbuildStep="find . -name \'*.su\' | sed \'s/[.]su$$/.cyclo/\' | xargs -r touch"',
               x, count=1)
    # assembler
    x = list_option(x, P + ".tool.assembler.option.definedsymbols", d["defs"], "definedSymbols")
    x = list_option(x, P + ".tool.assembler.option.includepaths", d["incs"], "includePath")
    x = value_option(x, P + ".tool.assembler.option.debuglevel",
                     P + ".tool.assembler.option.debuglevel.value." + DBG_VALUE[d["dbg"]])
    # C compiler
    x = value_option(x, CC_TOOL + ".option.debuglevel", CC_TOOL + ".option.debuglevel.value." + DBG_VALUE[d["dbg"]])
    x = value_option(x, CC_TOOL + ".option.optimization.level",
                     CC_TOOL + ".option.optimization.level.value." + OPT_VALUE[d["opt"]])
    x = list_option(x, CC_TOOL + ".option.definedsymbols", d["defs"], "definedSymbols")
    x = list_option(x, CC_TOOL + ".option.includepaths", d["incs"], "includePath")
    # linker
    x = re.sub(r'(superClass="' + P + r'\.tool\.c\.linker\.option\.script"[^>]*value=")[^"]*"',
               lambda m: m.group(1) + "${workspace_loc:/${ProjName}/" + d["script"] + '}"', x)
    # per-file overrides
    cfg_id = re.search(r'<cconfiguration id="([^"]+)"', x).group(1)
    cc_tool_id = re.search(r'<tool id="(' + re.escape(CC_TOOL) + r'\.\d+)"', x).group(1)
    infos = []
    for i, (f, s) in enumerate(sorted(d["overrides"].items())):
        n = new_id(name + f, str(1000000 + i))
        opts = [f'<option id="{CC_TOOL}.option.optimization.level.{n}1" name="Optimization level" '
                f'superClass="{CC_TOOL}.option.optimization.level" useByScannerDiscovery="false" '
                f'value="{CC_TOOL}.option.optimization.level.value.{OPT_VALUE[s["opt"]]}" valueType="enumerated"/>']
        if s["other"]:
            opts.append(f'<option id="{CC_TOOL}.option.otherflags.{n}2" name="Other flags" '
                        f'superClass="{CC_TOOL}.option.otherflags" useByScannerDiscovery="false" valueType="stringList">'
                        + "".join(f'<listOptionValue builtIn="false" value="{o}"/>' for o in s["other"]) + "</option>")
        infos.append(f'<fileInfo id="{cfg_id}.{n}" name="{os.path.basename(f)}" rcbsApplicability="disable" '
                     f'resourcePath="{f}" toolsToInvoke="{cc_tool_id}.{n}">'
                     f'<tool id="{cc_tool_id}.{n}" name="MCU/MPU GCC Compiler" superClass="{cc_tool_id}">'
                     + "".join(opts) + f'<inputType id="{CC_TOOL}.input.c.{n}3" superClass="{CC_TOOL}.input.c"/>'
                     + "</tool></fileInfo>")
    x = re.sub(r"\s*<fileInfo .*?</fileInfo>", "", x, flags=re.S)
    x = x.replace("</folderInfo>", "</folderInfo>" + "".join("\n\t\t\t\t\t" + i for i in infos), 1)
    # source entries with exclusions
    entries = []
    for top in SOURCE_FOLDERS:
        ex = [os.path.relpath(f, top) for f in d["excluded"] if f.startswith(top + "/")]
        attr = f'excluding="{"|".join(ex)}" ' if ex else ""
        entries.append(f'\t\t\t\t\t\t<entry {attr}flags="VALUE_WORKSPACE_PATH|RESOLVED" kind="sourcePath" name="{top}"/>')
    x = re.sub(r"<sourceEntries>.*?</sourceEntries>",
               "<sourceEntries>\n" + "\n".join(entries) + "\n\t\t\t\t\t</sourceEntries>", x, flags=re.S)
    return x, cfg_id, cc_tool_id


def render(descs, original):
    m = re.search(r'(<storageModule moduleId="org.eclipse.cdt.core.settings">)(.*?)(\n\t</storageModule>)', original, re.S)
    tmpl = re.search(r'\t\t<cconfiguration id="' + re.escape(P) + r'\.config\.exe\.debug\.\d+">.*?</cconfiguration>',
                     m.group(2), re.S).group(0)
    blocks, scanner = [], []
    for d in descs:
        x, cfg_id, cc_tool_id = build_config(tmpl, d)
        blocks.append(x)
        inp = re.search(r'<inputType id="(' + re.escape(CC_TOOL) + r'\.input\.c\.\d+)"', x).group(1)
        scanner.append(f'\t\t<scannerConfigBuildInfo instanceId="{cfg_id};{cfg_id}.;{cc_tool_id};{inp}">\n'
                       '\t\t\t<autodiscovery enabled="false" problemReportingEnabled="true" selectedProfileId=""/>\n'
                       '\t\t</scannerConfigBuildInfo>')
    out = original[:m.start(2)] + "\n" + "\n".join(blocks) + original[m.end(2):]
    out = re.sub(r'(<storageModule moduleId="scannerConfiguration">\s*<autodiscovery[^>]*/>).*?(\n\t</storageModule>)',
                 lambda mm: mm.group(1) + "\n" + "\n".join(scanner) + mm.group(2), out, flags=re.S)
    return out, [(d["name"], re.search(r'<cconfiguration id="([^"]+)"', b).group(1)) for d, b in zip(descs, blocks)]


def env_prefs(descs, configs):
    """CDT build environment: the CMake compiler's directory first on PATH, per configuration."""
    lines = ["eclipse.preferences.version=1"]
    for d, (name, cid) in zip(descs, configs):
        lines += [f"environment/project/{cid}/PATH/delimiter=\\:",
                  f"environment/project/{cid}/PATH/operation=prepend",
                  f"environment/project/{cid}/PATH/value={d['tooldir']}",
                  f"environment/project/{cid}/append=true",
                  f"environment/project/{cid}/appendContributed=true"]
    return "\n".join(lines) + "\n"


def launches(configs):
    """One .launch per configuration, from "final Debug.launch" (the debug probe settings stay as they are)."""
    t = open(LAUNCH_TEMPLATE).read()
    debug_id = dict(configs)["Debug"]
    out = {}
    for name, cid in configs:
        if name == "Debug":
            continue
        out[os.path.join(HERE, f"final {name}.launch")] = (
            t.replace("Debug/final.elf", f"{name}/final.elf").replace(debug_id, cid))
    return out


def canonical(text, path):
    """Content as CubeIDE sees it: .cproject compared as XML (attribute order and indentation ignored)."""
    if not path.endswith(".cproject"):
        return text
    import xml.etree.ElementTree as ET

    def walk(e):
        return (e.tag, tuple(sorted(e.attrib.items())), (e.text or "").strip(), tuple(walk(c) for c in e))
    return walk(ET.fromstring(re.sub(r"<\?.*?\?>", "", text)))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true", help="exit 1 if .cproject differs, write nothing")
    a = ap.parse_args()
    descs = [describe(p) for p in CONFIGS]
    original = open(CPROJECT).read()
    new, configs = render(descs, original)
    files = {CPROJECT: new, os.path.join(HERE, ".settings", "org.eclipse.cdt.core.prefs"): env_prefs(descs, configs),
             **launches(configs)}
    stale = [f for f, c in files.items()
             if not os.path.exists(f) or canonical(open(f).read(), f) != canonical(c, f)]
    for d in descs:
        print(f"{d['name']:8s} {d['opt']} {d['dbg']}  {len(d['defs'])} defines  {len(d['overrides'])} per-file  "
              f"{len(d['excluded'])} excluded  {d['script']}")
    if a.check:
        print("out of date: " + ", ".join(map(os.path.basename, stale)) if stale else "up to date")
        sys.exit(1 if stale else 0)
    for f in stale:
        open(f, "w").write(files[f])
        print("wrote", os.path.relpath(f, HERE))


if __name__ == "__main__":
    main()
