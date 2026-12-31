# ESP-IDF 5.5.0 and 5.5.1: after a NACK, i2c_master.c waits for the bus to go
# idle with no time limit. A slave that keeps a line low (the encoder, on a bad
# contact) then holds the calling task for ever: `ui` spins at its priority, the
# screen and the knob are dead until a restart.
#
# This compiles the driver with the wait of ESP-IDF 5.5.2: past the timeout of
# the transfer, the controller is reset, the bus is clocked free and the call
# returns an error. The installed ESP-IDF is not modified, and a version that
# has the fix is compiled as it is.

idf_component_get_property(i2c_dir esp_driver_i2c COMPONENT_DIR)
idf_component_get_property(i2c_lib esp_driver_i2c COMPONENT_LIB)
set(i2c_source "${i2c_dir}/i2c_master.c")

set(endless_wait [=[
            while (i2c_ll_is_bus_busy(hal->dev)) {
                __asm__ __volatile__("nop");
            }
]=])
set(bounded_wait [=[
            TickType_t start_tick = xTaskGetTickCount();
            while (i2c_ll_is_bus_busy(hal->dev)) {
                if ((xTaskGetTickCount() - start_tick) > ticks_to_wait) {
                    ESP_LOGE(TAG, "I2C bus is still busy but software timeout detected");
                    atomic_store(&i2c_master->status, I2C_STATUS_TIMEOUT);
                    s_i2c_hw_fsm_reset(i2c_master, true);
                    break;
                }
            }
]=])

file(READ "${i2c_source}" i2c_code)
string(REPLACE "${endless_wait}" "${bounded_wait}" i2c_fixed "${i2c_code}")

if(NOT i2c_fixed STREQUAL i2c_code)
    # Same file name: the linker fragment of the component goes by it.
    set(i2c_patched "${CMAKE_BINARY_DIR}/i2c_nack_timeout/i2c_master.c")
    set(i2c_previous "")
    if(EXISTS "${i2c_patched}")
        file(READ "${i2c_patched}" i2c_previous)
    endif()
    if(NOT i2c_previous STREQUAL i2c_fixed)
        file(WRITE "${i2c_patched}" "${i2c_fixed}")
    endif()

    get_target_property(i2c_sources ${i2c_lib} SOURCES)
    list(FIND i2c_sources "${i2c_source}" i2c_index)
    if(i2c_index EQUAL -1)
        message(FATAL_ERROR "i2c_nack_timeout: ${i2c_source} is not a source of ${i2c_lib}")
    endif()
    list(REMOVE_AT i2c_sources ${i2c_index})
    list(APPEND i2c_sources "${i2c_patched}")
    set_property(TARGET ${i2c_lib} PROPERTY SOURCES ${i2c_sources})
    target_include_directories(${i2c_lib} PRIVATE "${i2c_dir}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${i2c_source}")
    message(STATUS "I2C driver: wait after a NACK limited (fixed in ESP-IDF 5.5.2)")
elseif(i2c_code MATCHES "is_bus_busy\\(hal->dev\\)\\) {[ \n]*__asm__")
    message(FATAL_ERROR "i2c_nack_timeout: endless wait after a NACK in ${i2c_source}, "
                        "written in a way this file does not know")
endif()
