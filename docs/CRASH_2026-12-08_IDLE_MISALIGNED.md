# Crash 2026-12-08 09:57: "Instruction address misaligned" in IDLE

Status: **open, not diagnosed**. Written 2026-12-08 from the production log on kelso (Loki), without
the ELF of the running build. Times are Europe/Berlin.

## Problem

The controller rebooted on its own at about 09:57:25 after 2 d 13 h 39 min of uptime. Telegram showed
"ℹ️ Hydromat neu gestartet". It was a CPU exception, not a watchdog reset or an intended restart.

Crash record printed by `wdt_manager` after the reboot (`components/wdt_manager/crash_record.cpp`):

```
12-08 09:58:51 [W][wdt_manager:164]: Last crash: #2 FAULT mcause=0x0 mtval=0x0 pc=0x40805e9c
  ra=0x40808ace task=IDLE up=221977s fw=660360e0 bt=0x420f5de2 reason=Instruction address misaligned
```

- `mcause=0x0` = RISC-V *instruction address misaligned*: the CPU jumped to an address that is not a
  valid instruction boundary. Typical causes are a corrupt function pointer or vtable, a jump through a
  dangling object, or a return address overwritten on the stack (overflow or memory corruption).
- `task=IDLE`: the trap happened while the FreeRTOS idle task was current. The idle task runs idle
  hooks and frees the stacks/TCBs of deleted tasks, so an earlier heap or stack corruption can surface
  there long after the real bug.
- `pc` and `ra` are in HP SRAM (`0x408xxxxx`, IRAM code: FreeRTOS, ISR and `IRAM_ATTR` functions),
  `bt` in flash (`0x420xxxxx`, normal application/ESPHome code).
- `up=221977s` → the boot was 2026-12-05 20:17:49 (log: `ESPHome version 2025.4.2 compiled on Dec  5
  2026, 20:10:22`), so the crash happened at 09:57:26, right before the reboot log at 09:57:27.
- `fw=660360e0` = first 4 bytes of the ELF SHA-256 of the running build. The build came from about
  commit `a29c75d` (committed 20:10:36, 14 s after compile time; uncommitted changes are possible).

### Context before the crash

```
09:49:48 State IDLE -> WATER_FILLING          (tank fill, preset Mutter)
09:50:01 [WATER_FILLING] HIGH reached after 13 s - valve closed, EC check and pH correction queued
09:51:01 ALERT: PH_PLAUSIBILITY - 5.55 -> 6.83 in 60 s   (fresh water, expected)
09:52:01 [RESOLVED] PH_PLAUSIBILITY
         (no log lines: 10-min post-fill pH stabilisation, water_ops.cpp:53)
09:57:27 boot
```

No pump was running, the FSM was in IDLE waiting for the stabilisation, and there was no operator
action in the web UI that we know of. Vitals have no gap (the reboot took about 2 s). After the reboot
pH 6.5 and EC ~1600 were normal.

### Crash history

- `#1 INT_WDT` (interrupt watchdog on CPU0, `task=loopTask`, `fw=4fdaa904`, uptime 447307 s): an older
  build, reported at the boots on 2026-12-05. It is a different fault type and build.
- `#2 FAULT` (this one): the first crash of build `660360e0`.

The new code in that build (`556074d` acid pump dose/pulse calibration, `a29c75d` EC feeding,
`51503fe`/`7ef7deb` pH settle) adds **no** ISR, `IRAM_ATTR`, timer or task (checked with
`git show ... | grep`). "Pulse" there means pulse calibration of the pump, not pulse counting. The only
own task is the Shelly worker (`hal.cpp:141`, 6144 bytes stack), and the only own IRAM code is the panic
wrapper in `crash_record.cpp`. A direct link to the new commits is therefore **not** proven.

## Diagnosis guide

### 1. Get the ELF that matches `fw=660360e0`

The address decode only makes sense with the exact ELF. On the machine that flashed on 2026-12-05:

```bash
ELF=.esphome/build/plantos/.pioenvs/plantos/firmware.elf
sha256sum "$ELF" | cut -c1-8        # must print 660360e0
```

If it does not match (rebuilt since), check out `a29c75d`, run `task build` and compare again. ESP-IDF
builds are usually reproducible with the same toolchain and tree, but not guaranteed. With no match the
decode is only a hint. Since 2026-12-08 `task flash` / `task run` archive the ELF of every flashed
build in `elf-archive/` (`tools/archive-elf.sh`); later crashes decode with `task decode FW=<sha8> -- ...`.

### 2. Decode the addresses

```bash
task decode -- 0x40805e9c 0x40808ace 0x420f5de2
```

or directly with `riscv32-esp-elf-addr2line -pfiaC -e "$ELF" <addrs>`. Read it like this:

- `pc` is a jump target. If it decodes into the middle of a function, a bad pointer was called.
- `ra` is where the bad call came from. This is the most useful line.
- `bt` is the flash frame below. It shows which component was involved.

If `ra` points into FreeRTOS idle/task-delete code (`prvCheckTasksWaitingTermination`, `vPortFree`), it
is heap corruption → step 4. If it points into an ISR/driver (UART, I2C, GPIO), it is an ISR or DMA problem
→ step 5.

### 3. Check the log around the crash

On kelso (read-only):

```bash
cd /root/plantos-logging/alerts
./hydroq.py events "2026-12-08 09:40" "2026-12-08 10:00"
./hydroq.py log "2026-12-08 09:45" "2026-12-08 09:58" -l warn,error
./hydroq.py log -30d -g 'Last crash|ESPHome version'     # crash history
```

From the laptop: `tools/plantos-logs.py --from "08.12 09:40" --to "08.12 10:00"`.
Grafana: https://hydromat.kelsocorner.de/d/plantos-debug?from=1796719200000&to=1796721000000

### 4. Suspected heap or stack corruption

- Shelly worker stack: log `uxTaskGetStackHighWaterMark(shelly_task_)` from `loop()` (not from the task,
  see `LESSONS.md` §2) once a minute. Less than ~512 bytes left is too tight.
- Enable `CONFIG_FREERTOS_CHECK_STACKOVERFLOW=2` and `CONFIG_HEAP_POISONING_LIGHT` in the
  `esp32: framework: sdkconfig_options` block of `plantOS.yaml` for a test build. Overflow then fails
  fast at the source instead of later in IDLE.
- Log free heap and the largest free block (`heap_caps_get_largest_free_block`) every few minutes and
  look for a slow drop over the 2.5 days of uptime.
- Look for objects used after they were freed: callbacks or lambdas that capture `this` or references
  of short-lived objects (HTTP request objects, `std::string` buffers handed to the Shelly queue).

### 5. Suspected alignment (see `LESSONS.md` §1)

Crash #1 of January 2026 was a misaligned **store** (`mcause 0x7`) from a struct layout. A misaligned
**instruction address** (`0x0`) is a different class, but check new structs that go through a queue
or NVS (`AcidFlow`, `AcidDead`, `AcidCalPwm`, EC feeding records) for member order and alignment anyway.

### 6. Decide

- One crash in 2.5 days with no pattern: keep collecting. Every new `Last crash:` line gets added to the
  table below together with its decode.
- Same `ra`/`bt` twice: that is the bug, fix it there.
- Crashes cluster around a state (filling, dosing, night) → compare with `events` and narrow it down to
  that code path.

## Occurrences

| Date | Crash | pc / ra / bt | fw | State | Decode |
|---|---|---|---|---|---|
| 2026-12-08 09:57 | #2 FAULT, instr. addr misaligned, IDLE | 0x40805e9c / 0x40808ace / 0x420f5de2 | 660360e0 | IDLE, post-fill stabilisation | open |
