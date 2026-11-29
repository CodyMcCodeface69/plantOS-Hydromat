#pragma once
#include <string>

namespace esphome {
namespace wdt_manager {

// Crash record that survives the panic reboot (RTC_NOINIT memory).
//
// The ESP-IDF panic handler prints the backtrace only to the USB console, before WiFi/MQTT
// are up after the reboot, so over OTA/MQTT a crash leaves no trace. The linker wraps
// esp_panic_handler() (-Wl,--wrap=esp_panic_handler, added in __init__.py); the wrapper saves
// cause, PC, RA, task name and return-address candidates from the stack, then calls the
// original handler, which prints and reboots as before.
//
// Decode the addresses with the firmware.elf of the running build:
//   task decode -- 0x4200abcd 0x42001234 ...

/// "none" or one line: "#3 FAULT mcause=0x5 mtval=0x0 pc=0x... ra=0x... task=loopTask up=123s
///  bt=0x...,0x... reason=Load access fault". Kept until the next crash or a power cycle.
std::string last_crash_text();

}  // namespace wdt_manager
}  // namespace esphome
