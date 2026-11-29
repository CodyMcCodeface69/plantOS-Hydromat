// Crash record: see crash_record.h. Only for ESP-IDF on RISC-V (ESP32-C6).
#include "crash_record.h"

#if defined(USE_ESP_IDF) && defined(__riscv)

#include <cstdio>
#include <cstring>
#include "esp_attr.h"
#include "esp_timer.h"
#include "esp_app_desc.h"
#include "esp_private/panic_internal.h"
#include "riscv/rvruntime-frames.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace {

constexpr uint32_t kMagic = 0x43524153;  // "CRAS"
constexpr int kBacktrace = 8;
constexpr int kReasonLen = 48;
constexpr int kTaskLen = 16;
constexpr int kScanWords = 256;          // 1 KB of stack above SP

// Address windows on the ESP32-C6
constexpr uint32_t kRamLo = 0x40800000, kRamHi = 0x40880000;     // HP SRAM (stacks)
constexpr uint32_t kFlashLo = 0x42000000, kFlashHi = 0x42800000;  // flash-mapped code

struct CrashRecord {
    uint32_t magic;
    uint32_t count;       // crashes since the last power cycle
    uint32_t exception;   // panic_exception_t
    uint32_t mcause, mtval, pc, ra, sp;
    uint32_t uptime_s;
    uint32_t fw;          // first 4 bytes of the app ELF SHA-256
    uint32_t bt[kBacktrace];
    char task[kTaskLen];
    char reason[kReasonLen];
    uint32_t check;       // magic ^ count ^ pc: a garbage record after power-on fails this
};

RTC_NOINIT_ATTR CrashRecord s_rec;
bool s_in_panic = false;  // a fault inside the wrapper must not overwrite the record

bool valid() { return s_rec.magic == kMagic && s_rec.check == (kMagic ^ s_rec.count ^ s_rec.pc); }

void IRAM_ATTR copy_str(char *dst, const char *src, int n) {
    int i = 0;
    if (src) {
        for (; i < n - 1 && src[i]; i++) dst[i] = src[i];
    }
    dst[i] = '\0';
}

const char *exception_name(uint32_t e) {
    switch (e) {
        case PANIC_EXCEPTION_DEBUG: return "DEBUG";
        case PANIC_EXCEPTION_IWDT:  return "INT_WDT";
        case PANIC_EXCEPTION_TWDT:  return "TASK_WDT";
        case PANIC_EXCEPTION_ABORT: return "ABORT";
        case PANIC_EXCEPTION_FAULT: return "FAULT";
        default:                    return "?";
    }
}

}  // namespace

extern "C" void __real_esp_panic_handler(panic_info_t *info);

extern "C" void IRAM_ATTR __wrap_esp_panic_handler(panic_info_t *info) {
    if (!s_in_panic && info) {
        s_in_panic = true;
        uint32_t count = valid() ? s_rec.count + 1 : 1;
        // 1) Registers and stack: plain RAM reads only
        s_rec.magic = 0;
        s_rec.exception = (uint32_t) info->exception;
        const RvExcFrame *f = (const RvExcFrame *) info->frame;
        s_rec.pc = f ? f->mepc : (uint32_t) info->addr;
        s_rec.ra = f ? f->ra : 0;
        s_rec.sp = f ? f->sp : 0;
        s_rec.mcause = f ? f->mcause : 0;
        s_rec.mtval = f ? f->mtval : 0;
        s_rec.uptime_s = (uint32_t) (esp_timer_get_time() / 1000000);
        int n = 0;
        uint32_t sp = s_rec.sp & ~3u;
        if (sp >= kRamLo && sp < kRamHi) {
            const uint32_t *p = (const uint32_t *) sp;
            for (int i = 0; i < kScanWords && n < kBacktrace && (uint32_t) (p + i) < kRamHi; i++) {
                uint32_t v = p[i];
                if (v >= kFlashLo && v < kFlashHi && (v & 1u) == 0) s_rec.bt[n++] = v;
            }
        }
        for (; n < kBacktrace; n++) s_rec.bt[n] = 0;
        s_rec.task[0] = '\0';
        s_rec.reason[0] = '\0';
        s_rec.fw = 0;
        s_rec.count = count;
        s_rec.check = kMagic ^ count ^ s_rec.pc;
        s_rec.magic = kMagic;
        // 2) Things that may live in flash: last, so a nested fault keeps the record above
        copy_str(s_rec.reason, info->reason, kReasonLen);
        copy_str(s_rec.task, pcTaskGetName(nullptr), kTaskLen);
        const esp_app_desc_t *d = esp_app_get_description();
        s_rec.fw = (uint32_t) d->app_elf_sha256[0] << 24 | (uint32_t) d->app_elf_sha256[1] << 16 |
                   (uint32_t) d->app_elf_sha256[2] << 8 | d->app_elf_sha256[3];
    }
    __real_esp_panic_handler(info);
}

namespace esphome {
namespace wdt_manager {

std::string last_crash_text() {
    if (!valid()) return "none";
    char bt[kBacktrace * 11 + 1];
    int pos = 0;
    bt[0] = '\0';
    for (int i = 0; i < kBacktrace && s_rec.bt[i]; i++)
        pos += snprintf(bt + pos, sizeof(bt) - pos, "%s0x%08x", i ? "," : "", (unsigned) s_rec.bt[i]);
    char buf[320];
    snprintf(buf, sizeof(buf),
             "#%u %s mcause=0x%x mtval=0x%x pc=0x%08x ra=0x%08x task=%s up=%us fw=%08x bt=%s reason=%s",
             (unsigned) s_rec.count, exception_name(s_rec.exception), (unsigned) s_rec.mcause,
             (unsigned) s_rec.mtval, (unsigned) s_rec.pc, (unsigned) s_rec.ra, s_rec.task,
             (unsigned) s_rec.uptime_s, (unsigned) s_rec.fw, bt, s_rec.reason);
    return buf;
}

}  // namespace wdt_manager
}  // namespace esphome

#else

namespace esphome {
namespace wdt_manager {
std::string last_crash_text() { return "n/a"; }
}  // namespace wdt_manager
}  // namespace esphome

#endif
