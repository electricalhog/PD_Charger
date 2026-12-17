cmake_minimum_required(VERSION 3.22)

#
# This file is generated only once,
# and is not re-generated if converter is called multiple times.
#
# User is free to modify the file as much as necessary
#

# Setup compiler settings
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)


# Define the build type
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Debug")
endif()

# Set the project name
set(CMAKE_PROJECT_NAME final)

# Enable compile command to ease indexing with e.g. clangd
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)

# Core project settings
project(${CMAKE_PROJECT_NAME})
message("Build type: " ${CMAKE_BUILD_TYPE})

# Enable CMake support for ASM and C languages
enable_language(C ASM)

# Create an executable object type
add_executable(${CMAKE_PROJECT_NAME})

# Add STM32CubeMX generated sources
add_subdirectory(cmake/stm32cubemx)

# Link directories setup
target_link_directories(${CMAKE_PROJECT_NAME} PRIVATE
    # Add user defined library search paths
)

# Add sources to executable
target_sources(${CMAKE_PROJECT_NAME} PRIVATE
    # Add user sources here.  Hand-written sources belong here, not in
    # cmake/stm32cubemx/CMakeLists.txt, which CubeMX rewrites on generation.
    Core/Src/regulator.c
    Core/Src/pid_controller.c
    Core/Src/slope_comp.c
    Core/Src/adc_monitor.c
    Core/Src/il_sense.c
    Core/Src/dbg_trig.c
    Core/Src/buck_ccm.c
    Core/Src/unified_modulation.c
    Core/Src/unified_control.c
    Core/Src/debug_log.c
    Core/Src/pd_interface.c
    Core/Src/pd_policy.c
    Core/Src/pd_vbus.c
)

# Tracer IRQ priorities at the FreeRTOS syscall ceiling (5).  Without these
# tracer_emb_hw.c uses priority 0 for the TX DMA, and the LPUART1 ISR's
# xQueueSendFromISR() then trips configASSERT.  Set here because CubeMX
# regenerates tracer_emb_conf.h with no USER CODE section for them.
target_compile_definitions(stm32cubemx INTERFACE
    TRACER_EMB_TX_DMA_PRIORITY=5
    TRACER_EMB_TX_IRQ_PRIORITY=5
)

# Battery-load build (plans/lipo-load.md): a LiPo or a resistor on VBUS as
# a power sink, and no USB at all (the PD stack bypassed).  The USB-PD, UCPD,
# TCPP and tracer sources are left out (Core/Src/battery_no_usb.c stubs what
# the generated code still calls), every PD option must be off, OUTPUT_DIS is
# never asserted (it would short a pack) and only the debugger mailbox
# (`bu battery`) starts the regulator.  OFF: the USB-PD build, where only a
# negotiated contract drives VBUS (PD_OWNS_VBUS).
# No default: a build directory configured before this was an option (such as
# build/BatteryNext) must fail rather than quietly become a PD build with
# OUTPUT_DIS live.  Use a preset (Battery, Debug, EprPps) or -DBATTERY_LOAD=ON|OFF.
if(NOT DEFINED BATTERY_LOAD)
    message(FATAL_ERROR "BATTERY_LOAD is not set.  Configure with a preset (cmake --preset Battery | Debug | EprPps) "
                        "or -DBATTERY_LOAD=ON (battery / resistor, no USB) or -DBATTERY_LOAD=OFF (USB-PD).")
endif()
set(INDUCTOR_NH 4700 CACHE STRING "L1 in nH, as fitted (4700 IHLP6767, 1000 the 1 uH part of 2026-12-17)")
target_compile_definitions(stm32cubemx INTERFACE INDUCTOR_VALUE_NH=${INDUCTOR_NH}u)
option(IL_REF_DRIVE "AD8410A REF node driven from PB1 (OPAMP3 follower of DAC3 CH2)" OFF)
if(IL_REF_DRIVE)
    target_compile_definitions(stm32cubemx INTERFACE IL_REF_DRIVE=1u)
endif()
option(BATTERY_LOAD "Battery / resistor load on VBUS, no USB-PD stack" OFF)

# USB-PD VBUS path.  ON: the Type-C VBUS is this board's regulator output
# behind the output switch (Core/Src/pd_vbus.c); the X-NUCLEO-SRC1M1 BSP is
# left out of the link because it drives PC8 (OUTPUT_EN here, TCPP03 ENABLE
# on that shield) and reprograms ADC1/DMA, and the regulator only runs for a
# negotiated contract (PD_OWNS_VBUS in pd_interface.h).  OFF: the previous
# bench build (SRC1M1 BSP, default task starts the regulator at
# DEFAULT_TASK_TEST_VOLTAGE_MV, mailbox start/set-voltage allowed); use it
# only with nothing plugged into the Type-C receptacle.
# Defaults to ON in the USB-PD build, OFF with BATTERY_LOAD.
if(BATTERY_LOAD)
    set(PD_VBUS_PATH_CHARGER_DEFAULT OFF)
else()
    set(PD_VBUS_PATH_CHARGER_DEFAULT ON)
endif()
option(PD_VBUS_PATH_CHARGER "USB-PD VBUS through the regulator and output switch" ${PD_VBUS_PATH_CHARGER_DEFAULT})
# VCONN switches on GPIOs (pins in Core/Inc/pd_bench_config.h).  Needed for
# EPR entry: the source must power the cable e-marker to read it over SOP'.
option(PD_VCONN "Source VCONN through GPIO-driven switches" OFF)
# Bench dry run: the PD stack is told VBUS follows the contract, but the
# regulator never starts (Core/Src/pd_vbus.c).  For protocol tests (VCONN,
# SOP' cable discovery, EPR messages) with nothing taking power.
option(PD_BENCH_DRY_RUN "PD protocol without VBUS (regulator never starts)" OFF)
# Bench: be VCONN source at every attach, as if the CAD had seen the cable's
# Ra (ATTEMC).  For a cable whose e-marker shows no Ra at this end.
option(PD_BENCH_FORCE_VCONN "VCONN source at every attach (needs PD_VCONN)" OFF)
# Bench: offer 15 V (the buck load's gate drive needs 12-15 V), and 20 V as
# well.  At the 80 V/s up-slew both are reachable straight from 5 V
# (Core/Inc/pd_bench_config.h checks the transition budgets).
option(PD_BENCH_15V "Offer the 15 V PDO" OFF)
option(PD_BENCH_20V "Offer the 20 V PDO (needs PD_BENCH_15V)" OFF)
# Bench: a non-standard 24 V fixed PDO, in the buck-boost band at 24 V in.
option(PD_BENCH_24V "Offer a 24 V fixed PDO (bench only, not in the spec)" OFF)
# Bench: one SPR PPS APDO (5 V to 11/16/21 V, Current Limit in CCM and DCM),
# see PD_SRC_APDO_PPS_ENABLE in Core/Inc/pd_bench_config.h and plans/pps.md.
option(PD_BENCH_PPS "Offer an SPR PPS APDO" OFF)
# Bench: offer a 28 V fixed EPR PDO (position 8).  Needs VCONN for the
# e-marker check; see PD_EPR_PDO_28V_ENABLE in Core/Inc/pd_bench_config.h.
option(PD_BENCH_EPR_28V "Offer the 28 V EPR PDO (bench, needs PD_VCONN)" OFF)
# Bench: 36 and 48 V fixed EPR PDOs, each on top of the one below
# (PD_EPR_PDO_36V_ENABLE / _48V_ENABLE in Core/Inc/pd_bench_config.h).
option(PD_BENCH_EPR_36V "Offer the 36 V EPR PDO (bench, needs PD_BENCH_EPR_28V)" OFF)
option(PD_BENCH_EPR_48V "Offer the 48 V EPR PDO (bench, needs PD_BENCH_EPR_36V)" OFF)
# Bench: an EPR AVS APDO, 15-28 V at 140 W PDP (PD_EPR_AVS_ENABLE in
# Core/Inc/pd_bench_config.h), after the fixed EPR PDOs.
option(PD_BENCH_EPR_AVS "Offer an EPR AVS APDO 15-28 V (bench, needs PD_BENCH_EPR_28V)" OFF)

if(BATTERY_LOAD)
    foreach(opt PD_VBUS_PATH_CHARGER PD_VCONN PD_BENCH_DRY_RUN PD_BENCH_FORCE_VCONN PD_BENCH_15V PD_BENCH_20V
            PD_BENCH_24V PD_BENCH_PPS PD_BENCH_EPR_28V PD_BENCH_EPR_36V PD_BENCH_EPR_48V PD_BENCH_EPR_AVS)
        if(${opt})
            message(FATAL_ERROR "${opt} is ON with BATTERY_LOAD (the battery-load build has no USB). "
                                "Configure with: cmake --preset Battery")
        endif()
    endforeach()
    target_compile_definitions(stm32cubemx INTERFACE BATTERY_LOAD=1)
    target_sources(${CMAKE_PROJECT_NAME} PRIVATE Core/Src/battery_no_usb.c)
    set(BATTERY_NO_USB_SRCS
        TCPP/App/app_tcpp.c
        USBPD/App/usbpd.c USBPD/App/usbpd_pwr_if.c USBPD/App/usbpd_dpm_core.c
        USBPD/Target/usbpd_dpm_user.c USBPD/Target/usbpd_pwr_user.c USBPD/Target/usbpd_vdm_user.c
        Drivers/BSP/X-NUCLEO-SRC1M1/src1m1_usbpd_pwr.c
        Utilities/GUI_INTERFACE/data_struct_tlv.c Utilities/GUI_INTERFACE/bsp_gui.c Utilities/GUI_INTERFACE/gui_api.c
        Utilities/TRACER_EMB/tracer_emb.c Utilities/TRACER_EMB/tracer_emb_hw.c
        Middlewares/ST/STM32_USBPD_Library/Core/src/usbpd_trace.c
        Middlewares/ST/STM32_USBPD_Library/Devices/STM32G4XX/src/usbpd_cad_hw_if.c
        Middlewares/ST/STM32_USBPD_Library/Devices/STM32G4XX/src/usbpd_hw.c
        Middlewares/ST/STM32_USBPD_Library/Devices/STM32G4XX/src/usbpd_hw_if_it.c
        Middlewares/ST/STM32_USBPD_Library/Devices/STM32G4XX/src/usbpd_phy.c
        Middlewares/ST/STM32_USBPD_Library/Devices/STM32G4XX/src/usbpd_phy_hw_if.c
        Middlewares/ST/STM32_USBPD_Library/Devices/STM32G4XX/src/usbpd_pwr_hw_if.c
        Middlewares/ST/STM32_USBPD_Library/Devices/STM32G4XX/src/usbpd_timersserver.c
        Core/Src/pd_policy.c Core/Src/pd_vbus.c)
    list(TRANSFORM BATTERY_NO_USB_SRCS PREPEND ${CMAKE_SOURCE_DIR}/)
    set_source_files_properties(${BATTERY_NO_USB_SRCS}
        DIRECTORY ${CMAKE_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/cmake/stm32cubemx
        PROPERTIES HEADER_FILE_ONLY ON)
endif()

if(PD_VBUS_PATH_CHARGER)
    target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE PD_VBUS_PATH_CHARGER=1)
    # The generated lists add it twice (application sources and the
    # STM32_Drivers object library), so drop it in both directory scopes.
    set_source_files_properties(
        ${CMAKE_SOURCE_DIR}/Drivers/BSP/X-NUCLEO-SRC1M1/src1m1_usbpd_pwr.c
        DIRECTORY ${CMAKE_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/cmake/stm32cubemx
        PROPERTIES HEADER_FILE_ONLY ON)
endif()
if(PD_BENCH_DRY_RUN)
    if(NOT PD_VBUS_PATH_CHARGER)
        message(FATAL_ERROR "PD_BENCH_DRY_RUN needs PD_VBUS_PATH_CHARGER")
    endif()
    target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE PD_BENCH_DRY_RUN=1)
endif()
if(PD_VCONN)
    if(NOT PD_VBUS_PATH_CHARGER)
        message(FATAL_ERROR "PD_VCONN needs PD_VBUS_PATH_CHARGER")
    endif()
    # _VCONN_SUPPORT also gates the VCONN calls in the USBPD device driver
    # (usbpd_pwr_hw_if.c), which builds from the stm32cubemx interface.
    target_compile_definitions(stm32cubemx INTERFACE _VCONN_SUPPORT PD_VCONN_ENABLE=1)
endif()
if(PD_BENCH_FORCE_VCONN)
    if(NOT PD_VCONN)
        message(FATAL_ERROR "PD_BENCH_FORCE_VCONN needs PD_VCONN")
    endif()
    target_compile_definitions(stm32cubemx INTERFACE PD_BENCH_FORCE_VCONN=1)
endif()
if(PD_BENCH_15V)
    if(NOT PD_VBUS_PATH_CHARGER)
        message(FATAL_ERROR "PD_BENCH_15V needs PD_VBUS_PATH_CHARGER")
    endif()
    target_compile_definitions(stm32cubemx INTERFACE PD_BENCH_15V=1)
endif()
if(PD_BENCH_20V)
    if(NOT PD_BENCH_15V)
        message(FATAL_ERROR "PD_BENCH_20V needs PD_BENCH_15V")
    endif()
    target_compile_definitions(stm32cubemx INTERFACE PD_BENCH_20V=1)
endif()
if(PD_BENCH_24V)
    target_compile_definitions(stm32cubemx INTERFACE PD_BENCH_24V=1)
endif()
if(PD_BENCH_PPS)
    if(NOT PD_VBUS_PATH_CHARGER)
        message(FATAL_ERROR "PD_BENCH_PPS needs PD_VBUS_PATH_CHARGER")
    endif()
    target_compile_definitions(stm32cubemx INTERFACE PD_BENCH_PPS=1)
endif()
if(PD_BENCH_EPR_28V)
    if(NOT PD_VCONN)
        message(FATAL_ERROR "PD_BENCH_EPR_28V needs PD_VCONN (EPR entry checks the cable e-marker)")
    endif()
    target_compile_definitions(stm32cubemx INTERFACE PD_BENCH_EPR_28V=1)
endif()
if(PD_BENCH_EPR_36V)
    if(NOT PD_BENCH_EPR_28V)
        message(FATAL_ERROR "PD_BENCH_EPR_36V needs PD_BENCH_EPR_28V")
    endif()
    target_compile_definitions(stm32cubemx INTERFACE PD_BENCH_EPR_36V=1)
endif()
if(PD_BENCH_EPR_48V)
    if(NOT PD_BENCH_EPR_36V)
        message(FATAL_ERROR "PD_BENCH_EPR_48V needs PD_BENCH_EPR_36V")
    endif()
    target_compile_definitions(stm32cubemx INTERFACE PD_BENCH_EPR_48V=1)
endif()
if(PD_BENCH_EPR_AVS)
    if(NOT PD_BENCH_EPR_28V)
        message(FATAL_ERROR "PD_BENCH_EPR_AVS needs PD_BENCH_EPR_28V")
    endif()
    target_compile_definitions(stm32cubemx INTERFACE PD_BENCH_EPR_AVS=1)
endif()

# Add include paths
target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE
    # Add user defined include paths
)

# Add project symbols (macros)
target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE
    # Add user defined symbols
)

# Control-loop sources at -O2 in every build type (they keep -g3 in Debug).
# -fno-math-errno: sqrtf compiles to VSQRT instead of libm's errno wrapper
# (2026-12-12, PID ISR time; the ISR never passes a negative argument).
# At -O0 the PID ISR took 67 us of its 50 us period in boost and the Timer A
# period ISR 2 us of 5 us, starving every lower-priority interrupt and task
# (bench, 2026-09-28 evening, DWT counts in regulator_cyc_*).
set_source_files_properties(
    Core/Src/regulator.c Core/Src/adc_monitor.c Core/Src/pid_controller.c Core/Src/buck_ccm.c
    Core/Src/slope_comp.c Core/Src/debug_log.c Core/Src/stm32g4xx_it.c
    DIRECTORY ${CMAKE_SOURCE_DIR}
    PROPERTIES COMPILE_OPTIONS "-O2;-fno-math-errno")

# Remove wrong libob.a library dependency when using cpp files
list(REMOVE_ITEM CMAKE_C_IMPLICIT_LINK_LIBRARIES ob)

# Add linked libraries
target_link_libraries(${CMAKE_PROJECT_NAME}
    stm32cubemx

    # Add user defined libraries
)
