cmake_minimum_required(VERSION 3.20)

set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_SOURCE_DIR}/cmake/arm-none-eabi.cmake" CACHE FILEPATH "Toolchain file")

project(FluxWhisperV2 LANGUAGES C ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

set(LDSCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/ldscripts/AT32F435xC_512K_SRAM.ld")

# AT32F435 CMSIS & Standard Peripheral Library sources
set(AT32_DRIVER_SOURCES
    drivers/cmsis/cm4/device_support/startup_at32f435_437.s
    drivers/cmsis/cm4/device_support/system_at32f435_437.c
    drivers/periph/src/at32f435_437_adc.c
    drivers/periph/src/at32f435_437_crc.c
    drivers/periph/src/at32f435_437_crm.c
    drivers/periph/src/at32f435_437_debug.c
    drivers/periph/src/at32f435_437_dma.c
    drivers/periph/src/at32f435_437_edma.c
    drivers/periph/src/at32f435_437_flash.c
    drivers/periph/src/at32f435_437_gpio.c
    drivers/periph/src/at32f435_437_misc.c
    drivers/periph/src/at32f435_437_pwc.c
    drivers/periph/src/at32f435_437_tmr.c
    drivers/periph/src/at32f435_437_usart.c
    drivers/periph/src/at32f435_437_wdt.c
)

# BSP layer sources
set(BSP_SOURCES
    bsp/at32f435_437_int.c
    bsp/bsp_sram_ext.c
    bsp/bsp_clock.c
    bsp/bsp_gpio.c
    bsp/bsp_uart.c
    bsp/bsp_adc_sync.c
    bsp/bsp_adc_sense.c
    bsp/bsp_flash.c
)

# Application layer sources
set(APP_SOURCES
    app/app_level.c
    app/app_power.c
    app/app_wave.c
    app/app_energy.c
    app/app_led.c
    app/app_cmd.c
    app/main.c
)

add_library(at32_drivers STATIC ${AT32_DRIVER_SOURCES})
target_include_directories(at32_drivers PUBLIC
    drivers/cmsis/cm4/core_support
    drivers/cmsis/cm4/device_support
    drivers/periph/inc
    bsp
)
target_compile_definitions(at32_drivers PUBLIC
    AT32F435CCT7
    USE_STDPERIPH_DRIVER
    HEXT_VALUE=12000000U
)
target_compile_options(at32_drivers PRIVATE -O2 -g3 -Wall)

add_executable(${PROJECT_NAME}.elf
    ${BSP_SOURCES}
    ${APP_SOURCES}
)

target_include_directories(${PROJECT_NAME}.elf PRIVATE
    bsp
    app
)

target_compile_options(${PROJECT_NAME}.elf PRIVATE
    -O2 -g3 -Wall -Wextra -Wno-unused-parameter
)

target_link_libraries(${PROJECT_NAME}.elf PRIVATE
    at32_drivers
    -Wl,--start-group -lc -lm -lnosys -Wl,--end-group
)

target_link_options(${PROJECT_NAME}.elf PRIVATE
    -T${LDSCRIPT}
    -Wl,-Map=${CMAKE_BINARY_DIR}/${PROJECT_NAME}.map,--cref
    -Wl,--print-memory-usage
)

set_target_properties(${PROJECT_NAME}.elf PROPERTIES
    LINK_DEPENDS ${LDSCRIPT}
)

add_custom_command(TARGET ${PROJECT_NAME}.elf POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O ihex $<TARGET_FILE:${PROJECT_NAME}.elf> ${CMAKE_BINARY_DIR}/${PROJECT_NAME}.hex
    COMMAND ${CMAKE_OBJCOPY} -O binary -S $<TARGET_FILE:${PROJECT_NAME}.elf> ${CMAKE_BINARY_DIR}/${PROJECT_NAME}.bin
    COMMAND ${CMAKE_SIZE} --format=berkeley $<TARGET_FILE:${PROJECT_NAME}.elf>
    COMMENT "Generating ${PROJECT_NAME}.hex / ${PROJECT_NAME}.bin and printing size"
)
