Build and flash outside STM32CubeIDE

Prereqs
- GNU Arm Embedded Toolchain in PATH (arm-none-eabi-gcc, objcopy, etc.)
- One flasher:
  - STM32CubeProgrammer CLI (STM32_Programmer_CLI) in PATH, or
  - OpenOCD in PATH

Build
- In a Bash shell:
  cd STM32CubeIDE/final
  make -j

Artifacts are in STM32CubeIDE/final/build:
- final.elf, final.hex, final.bin, final.map

Flash
- Default uses STM32CubeProgrammer:
  make flash
- To use a specific probe serial:
  make flash STLINK_SN=YOUR_SERIAL
- To use OpenOCD instead:
  make flash FLASH_TOOL=openocd

Clean
  make clean

STM32CubeIDE
- The build of record is CMake (CMakePresets.json; the bench tools flash build/<preset>/final.elf).
  The CubeIDE build configurations Debug, EprPps, Battery and Release are generated from those presets:
  python3 cubeide_sync.py           (after any CMakeLists.txt / preset / source-list change)
  python3 cubeide_sync.py --check   (exit 1 if .cproject is stale)
  Don't edit compiler/linker settings in the CubeIDE dialogs; change CMake and re-run the script.
- Each CubeIDE configuration builds into STM32CubeIDE/final/<config>/ with the same compiler as CMake
  (arm-none-eabi-gcc on PATH, prepended per configuration in .settings/org.eclipse.cdt.core.prefs).
  2026-12-12: every object file of all four matched the CMake build (code, data, relocations).
- One launch file per configuration (final <config>.launch).
- CubeIDE 1.19's ST plugins need Java 21: stm32cubeide.ini must use the bundled JRE
  (plugins/com.st.stm32cube.ide.jre.linux64_*/jre/bin/java), not a system Java 17.

Notes
- The Makefile mirrors the include paths, defines, and linker script from the CubeIDE project to stay compatible.
- USB-PD core is linked from the prebuilt library at Middlewares/ST/STM32_USBPD_Library/Core/lib.
