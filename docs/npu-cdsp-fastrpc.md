# SM8750 CDSP / FastRPC Stack (`PianoCdsp` + `PianoFastrpc`)

## Overview
- Drivers live under `drivers/soc/npu/PianoCdsp/` and `drivers/soc/npu/PianoFastrpc/`, built by `tools/build-support/drivers.py --groups npu` and linked via `boards/piano/kc-modules.txt`.
- Both drivers are **opt-in** in code defaults (`piano-cdsp=0`, `piano-fastrpc=0`). Enable them via `boot-args` (`piano-cdsp=1 piano-cdsp-delay=10 piano-fastrpc=1`).
- `Sm8750Sensors` file-service carve-out was migrated from `cdsp@9d200000` to `camera@9b300000` / `camera-2@9bb00000` (rollback toggle: `SM8750_DSP_MEMORY_CDSP_CARVEOUT=1`).

## Userland CDSP Shell Libraries (`dsp_a` is ext4)
- On Xiaomi Pad 8 Pro (`piano`), stock `dsp_a` (`/dev/sde10`) uses **ext4** rather than FAT, so `PianoFastrpc`'s FAT reader returns `ENOENT`.
- Because `/` is sealed read-only APFS, `PianoFastrpc` falls back from `/usr/lib/npu-dsp` (`PF_LIBDIR_DEFAULT`) to **`/private/var/piano/npu-dsp`** (`PF_LIBDIR_STAGED`) on the writable Data volume.
- Use `tools/installer/npu_dsp.py` (read-only mount inside RAM installer; never writes to `dsp_a`) to extract and verify the three 32-bit little-endian Hexagon ELFs:
  - `fastrpc_shell_unsigned_3`
  - `libc++.so.1`
  - `libc++abi.so.1`
- Optional smoke-test skeleton (for verifying `serve opens/reads > 0`): `libsysmonquery_skel.so`.
- Zero proprietary DSP ELFs are stored in Git.

## macOS 27.3 (`26C62`) Implementation Notes
- **`PfBufferMemory::initDma`** ([PianoFastrpcDma.cpp](../drivers/soc/npu/PianoFastrpc/PianoFastrpcDma.cpp)):
  - Combining `kIOMemoryPageable | kIOMapWriteCombineCache` on `kernel_task` panics inside `IOBufferMemoryDescriptor::initWithPhysicalMask` on `26C62`.
  - For `kernelView == true`, drop `kIOMemoryPageable` (wired, `kIOMemoryAutoPrepare`) and do not call `prepare()`/`complete()` on the auto-prepared descriptor.
- **`boot-args` integrity guard** ([tools/boot-build-kc.py](../tools/boot-build-kc.py)):
  - Full persistent-data desktop images with `--project-image` must retain `piano-boot-guard`, `piano-boot-guard-exec`, `piano-reset-to`, `sm8750-dpu`, `sm8750-sensors`, `piano-power-policy`, and `sm8750-sleep-wake` (override only with `--allow-minimal-boot-args`).
  - Dropping `piano-boot-guard` leaves the 32 s Gunyah watchdog unpinged and resets with `SDAM2 0x6e = 0x70`.

## End-to-End Verification (`tools/fastrpc-probe/fastrpc_probe.c`)
Build on macOS host (do not run CLT stubs on tablet):
```sh
clang -arch arm64e -O2 -Wall -Wextra -Werror tools/fastrpc-probe/fastrpc_probe.c \
  -framework IOKit -framework CoreFoundation -o fastrpc_probe
codesign -f -s - --identifier org.piano.fastrpc-probe fastrpc_probe
```
Modes:
- `fastrpc_probe basic` — `GET_DSP_INFO` + `remotectl.open("adsp_default_listener")` + `END_PROCESS`
- `fastrpc_probe serve [URI]` — triggers reverse file service (`serve opens/reads/bytes`)
- `fastrpc_probe dma [CYCLES] [HOLD_MS]` — `ALLOC` + `IOConnectMapMemory64` WC readback + `MEM_MAP`/`MEM_UNMAP` + `END_PROCESS` + `FREE`
- `fastrpc_probe kill` — `SIGKILL` mid-session teardown verification

## Known Open Items
- **CDSP DDR bandwidth voting**: `PianoCdsp::thermalMilli()` queries `sm8750-thermal-board-temps` on `Sm8750Thermal`, which does not yet expose that platform function (`ddr_votes` remains `0` while `sessions=1`).
- **Physical sleep/wake cycle**: `sm8750-sleep-wake=0x3` wakes only on power key / lid hall sensor, so automated remote `pmset sleepnow` testing is intentionally skipped. Validate a manual power-button sleep/wake cycle before flipping `piano-cdsp`/`piano-fastrpc` defaults to `1`.
