# NVIDIA capture: first-invalidation trace

This is diagnostic tooling, not a fix. It does not rebuild or deploy `version.dll`,
modify ReShade/NVIDIA binaries on disk, change settings, or override capture results.
The explicitly opt-in `-ExperimentalAllocation4K` mode below changes two session
memory fields before allocation; the other modes remain read-only.
All generated evidence stays under the already-ignored `build/nvidia-capture/`.
Logs can contain local paths and application details; inspect them before sharing.

## What is established

- The user confirmed 4K capture works without the installed ReShade stack. With it,
  2560x1440 and 1440x2560 work; 3840x2160, 2160x3840 and 1620x2880 fail.
- Do not classify a recording using only `RefreshSettings: Capture Proc WxH`.
  The 23:13:59 session on 2026-09-05 initially advertised 1620x2880, but published
  1440x2560 at 23:14:00.830 before the writer started. It is **not** evidence that
  1620x2880 succeeded. Keep requested/advertised size separate from delivered size.
- The game uses D3D12. `FBCToDx9` names NVIDIA's capture backend, not the game API.
- The user reports Alt+Z opens inside the game at 1440p or below, but on the
  first/other monitor above that boundary. The capture logs corroborate a change
  in NVIDIA's target classification: the high-resolution state reports
  `GetFullscreenState` with `0 x 0` and an empty process, whereas at 2560x1440
  it identifies `imasscprism.exe` and enables UI redirection. This is evidence
  of a shared routing/capture symptom, not proof of the rejecting predicate.
- Capture buffer creation and setup succeed before the first grab invalidates.
  Allocation failure, a hard 1440p ceiling, and ReShade core alone are not proven.
  The installed stack also includes add-ons and a 1.5x internal rendering scale.
- NvFBC executes in the capture `nvcontainer.exe`, not the game. Adding hooks to
  Localify alone would not expose this first-grab state.

## Prepare evidence without attaching

Use 64-bit PowerShell, elevated if reading the capture process modules requires it.
Identify the **current** CNTNR PID on `CFrameProviderFBCToDx9::Initialize` lines in
`C:\ProgramData\NVIDIA Corporation\ShadowPlay\CaptureCore.log`; do not select the
other container that merely relays NvFBC log messages. The script verifies that
the selected process is `nvcontainer` with the expected `capcore64.dll` loaded.

```powershell
.\utils\Trace-NvCapture.ps1 -GameDirectory 'J:\DMM\SONGforPRISM' -CaptureProcessId 24628
```

The example PID is historical: replace it when the capture service restarts.
This snapshots the available logs, records timestamps/hashes and prepares the
debugger scripts. Missing/locked logs are recorded in the snapshot manifest.
Copies are best-effort live snapshots, not an atomic cross-process timeline.

## Trace one failure

Requires Microsoft's **x64 CDB executable and its matching companion DLLs**, from
[Debugging Tools for Windows](https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/debugger-download-tools).
`dbghelp.dll` alone is not a debugger. This script installs nothing.
The PowerShell parser, preparation mode and refusal paths have been exercised.
CDB 10.0.29617.1000 was extracted from Microsoft's WinDbg 1.2606.22001.0 bundle
into the ignored `build/debugger/runtime/amd64/` directory, without installation.
Both `cdb.exe` and `dbgeng.dll` have valid Microsoft Authenticode signatures.
The CDB executable's SHA-256 is
`5F54ABAFCA3AE5638BBF807D402FABB350A64575C1DFA9FBFC7F5732DF5BEE67`.

Disposable x64 fixture tests passed for an already-loaded DLL, deferred DLL load,
a stale unloaded-module entry, and unload/reload before the hit. Each test checked
the decoded frame/max/flag/status values, automatic detachment, and successful
execution of the same function after detach. The fixture and downloaded tools
are local artifacts, not repository dependencies. A completed NVIDIA live trace
is summarized below.

```powershell
.\utils\Trace-NvCapture.ps1 -GameDirectory 'J:\DMM\SONGforPRISM' -CaptureProcessId 24628 `
    -Attach -CdbPath '.\build\debugger\runtime\amd64\cdb.exe'
```

Run in an interactive terminal. Wait for `NVFBC_TRACE_WAITING`, then attempt one
recording with the known failing configuration. NvFBC is often unloaded while
idle, so the module-load event arms the breakpoint when recording starts.
`NVFBC_TRACE_ARMED` and the breakpoint listing confirm it was installed.
The startup probe lists **loaded** modules only (`lm 1mo`); a stale unloaded
NvFBC entry from an earlier recording must not arm an absolute hardware address.
The unload filter is installed only after load, when the module base is known.

The trace uses a hardware execution breakpoint: it does not replace an instruction
with INT3. It still briefly pauses NVIDIA's process at attachment, module events,
and the first invalidation, so the trace can perturb timing. Do not attach during
a recording you want to preserve. On the hit, CDB prints the state and uses
`.detach /h` followed by `q` to detach automatically, marking the outstanding
hardware-breakpoint exception as handled. Plain `qd` at this breakpoint left
the fixture with an unhandled `0x80000004` exception; do not substitute it.
The symbol path is local-only to avoid network symbol lookups during the pause.
Do not treat success/failure while attached as a clean
timing control. Do not attach a second debugger to the same process.

If no hit occurs, interrupt with **Ctrl+C**, then enter **`.detach /h` followed
by `q`** at the CDB prompt. Do not close/force-kill the debugger or terminate
the NVIDIA process. The runner intentionally has no force-kill timeout. No
`NVFBC_TRACE_COMPLETE` means no completed observation, not capture success.
Overlay target/monitor selection can fail before NvFBC loads or reaches this
branch. A no-hit trace cannot distinguish those earlier failures; preserve the
snapshot logs and investigate UI redirection/presentation tracking next.

## Version gate and breakpoint meaning

### Compare a working first grab

Add `-FirstGrab` to the same command to capture the first non-null frame-info
entry into `CheckGrabInfo`, whether or not it will invalidate. It stops at
`NvFBC64+0x2AF6F` before the incoming status is saved/cleared; both printed
`internal24` values therefore read the incoming field. This is a first attempt,
not necessarily the first delivered frame. Confirm recording success separately
from the capture log. The existing invalidation probe remains the default.

This mode checks the exact five-byte instruction `45 8B 74 24 24`, uses the same
one-shot hardware breakpoint and handled detach, and records its mode in metadata.
Disposable fixture checks passed for preloaded, delayed-load, stale-unloaded and
unload/reload cases, including executing the probed instruction after detach.
The default invalidation mode also passed a regression fixture check.

For the next comparison, keep ReShade/add-ons, orientation, monitor and rendering
scale unchanged; change only the game resolution to the known-working
1440x2560. Stop the short recording manually after the debugger detaches if it
continues recording. Do not infer success from the debugger's completion marker.

Static follow-up: `GetMaxRes` enumerates modes through the imported display-mode
API at `0x27305`/`0x2736D`, selects larger aligned-buffer footprints at
`0x27310`-`0x27336`, and permits optional plugin overrides. The first-grab private
driver call is reached through wrapper `0x9F470`, which resolves interface ID
`0x0523AA9F` and invokes it at `0x9F518`. The returned frame-info is subsequently
passed to `CheckGrabInfo` at `0x2AB2A`. These observations locate useful comparison
points; they do not identify the driver-side rejection predicate.

The script refuses other binary hashes. Re-inspect after a driver/app update;
do not just change the expected hash to make an old offset run.

| Binary | Inspected version | SHA-256 |
| --- | --- | --- |
| System32/NvFBC64.dll | 6.14.15.9649 | `A702F57279CC0A916D2FE1FBE6833FB5821C8FEDE22C6CBA6CDA4CE5978AD56F` |
| NVIDIA App/ShadowPlay/capcore64.dll | 11.0.8.299 | `1A23213C32E9E4514D4DAC6A34A6AFC47633990C0DF6DB544FB910B906787234` |

`NvFBC64+0x2B010` is the generic `CheckGrabInfo` invalidation branch, after a
possible maximum-dimension update but before its state is lost. It is not the
separate `TargetPID invalid` branch. Registers and offsets below come from this
binary's assembly, not an assumed public SDK struct layout.

| Output | Meaning at this breakpoint |
| --- | --- |
| `RSI` / `core` | Capture core pointer |
| `R12` / `info` | Private frame information pointer |
| `frame` | DWORD width/height at `info+0`, `info+4` |
| `max` | Stored maximum at `core+0x1C`, `core+0x20` |
| `flag14` | Nonzero DWORD at `info+0x14` entering this invalidation path; exact field name unverified |
| `internal24_before` | Incoming driver-internal status preserved in `R14D` |
| `internal24_now` | Current DWORD at `info+0x24`, potentially changed during validation |
| `plugin` | Pointer at `core+0x648`, used by the optional max-update call |

The trace includes 64 bytes of frame information, a short stack and loaded-module
details. If frame dimensions exceed stored maxima and `plugin` is nonzero, the
max-update branch was eligible; this does **not** establish its return value or
prove an undersized allocation. Do not equate `internal24` blindly with the public
SDK's diagnostic enum. Use the corresponding installed DLL's status mapping.

The inspected `capcore64+0x375D0` error handler retries through ten invalidations
without a local recreation call. That explains the repeated log entries, but
does not identify what first invalidated the session or exclude recovery elsewhere.

## First live observation (2026-09-06)

### Driver-capacity probe

`-DriverCapacity` (mutually exclusive with `-FirstGrab`) traces the first call
to the candidate capacity predicate in `nvd3dumx.dll`, still in the capture
container. It logs once and detaches without modifying data or skipping a check.
It may observe a sufficient buffer; completion alone does not prove failure.

The inspected driver has SHA-256
`A33433386F7FA6A9450E494B70BA7359F53803DB48A2440AF58C524BF87D640A`.
At RVA `0x2ED5AD`, `cmp r8d,eax` compares available bytes against required bytes.
The preceding instructions decode width and height minus one from a packed word
at `[object+0x2A90]->+0x30` and compute
`align_up(width * 4, 256) * height`. If capacity is smaller, `0x2ED5B8` stores
`NVFBC_DRV_ERR_GRAB_RESOLUTION_CHANGED` at `object+0xF548`. Several caller paths
copy that result to the frame-info status and set its invalidation flag.
The live comparison below confirms this predicate rejects the failing capture.

The probe gates the exact driver path/hash and three-byte instruction
`44 3B C0`. Deferred load, already-loaded, stale unloaded entry, unload/reload,
post-detach execution, and the two existing probe modes passed disposable tests.
Driver offsets must be re-inspected after a driver update.

### Confirmed allocation mismatch

The capacity trace at 02:35:31.895 sampled a successful 1440x2560 recording:
`capacity_bytes=15073280 required_bytes=15073280 insufficient=0`. That recording
saved 8108 frames / 135322 ms. It occurred before the user switched to 2160x3840,
so it must not be described as the failing sample.

After rearming, the 02:43:29.109 trace sampled the failing 2160x3840 capture:
`capacity_bytes=15073280 required_bytes=33423360 insufficient=1`, packed dimensions
`0x021BCEFF`. Both debuggers logged completion and detached. The raw bundles are
`build/nvidia-capture/20260905T183113689Z-3eb427bc/` and
`build/nvidia-capture/20260905T184002214Z-c2b51bc3/`, respectively.

NvFBC's allocation calculation at `0x29AE7`-`0x29B13` explains the exact capacity:
it computes both `align_up(maxWidth*4,256)*maxHeight` and
`align_up(maxHeight*4,256)*maxWidth`, taking the larger. With stored dimensions
2560x1440 these are 14745600 and 15073280 bytes. It writes the chosen size into
the private creation arguments at `0x29BFE` and calls the driver at `0x29CF3`.
This establishes a too-small allocation derived from the stored display limit,
not an out-of-memory allocation failure. Why the ReShade configuration makes
this path inadequate while the reported no-ReShade baseline works remains open.

A candidate corrective experiment is to increase the session's stored dimensions
before this allocation, allowing its normal allocation and validation to run.
The `-ExperimentalAllocation4K` switch implements this one-shot experiment. It
changes process memory, unlike the read-only probes, and needs explicit approval
before live use. The user requested the test procedure, then confirmed step 1
(ReShade enabled, 2160x3840, recording stopped) before preparation on 2026-09-06.
The successful live outcome and failed unmodified follow-up control are recorded
below.
Do not increase only the driver's reported capacity or suppress its rejection:
neither operation would allocate the missing storage. No permanent fix is claimed.

The experiment gates the same NvFBC/capcore hashes and the six instruction bytes
`8B 4B 1C 8B 43 20` at `NvFBC64+0x29AE7`, before either allocation dimension is
read. It refuses any original dimensions other than exactly 2560x1440. On the
first hit only, it writes 3840x2160 to `core+0x1C/+0x20`, verifies readback, and
detaches handled. NvFBC then performs its normal allocation, whose expected
rotation-safe size is 33423360 bytes. This expected number is not an observation
of successful allocation or recording. No capacity field, return value, or
validation branch is overridden. Changed session fields remain until the session
is destroyed; detaching does not restore them. Stop recording before a control
run and confirm that a fresh session again reports the original dimensions.

Disposable fixture checks cover preloaded, deferred-load, stale-unloaded, and
unload/reload cases, field readback and size calculation, successful post-detach
execution without a second override, plus regression checks of all read-only
modes. An unexpected-dimensions fixture also confirmed refusal without modifying
either field and successful execution after detach. Fixtures remain ignored
local artifacts.

```powershell
.\utils\Trace-NvCapture.ps1 -GameDirectory 'J:\DMM\SONGforPRISM' -CaptureProcessId 24628 `
    -ExperimentalAllocation4K -Attach -CdbPath '.\build\debugger\runtime\amd64\cdb.exe'
```

Use the current capture PID. Wait for `NVFBC_TRACE_WAITING`, start one recording,
then stop after 10-15 seconds if it continues. Verify the saved playable file,
input versus encoded dimensions, and capture log; completion of the memory edit
alone is not evidence of a fix. Compare a fresh session without the override.

### Successful allocation experiment (03:10, 2026-09-06)

The one-shot override hit at 03:10:35.362 UTC+8 and verified the stored dimensions
changing from 2560x1440 to 3840x2160. CDB logged completion, detached, and exited
successfully. Normal capture-buffer creation returned status zero at 03:10:35.453.
The expected allocation is 33423360 bytes; this run did not directly sample the
driver's resulting capacity field.

With the user's 2160x3840/ReShade configuration, NVIDIA recorded and saved 750
video frames (approximately 12.5 seconds) before the user stopped it. Capture and
encoder logs both reported 2160x3840, and the saved AV1 MP4 independently reported
2160x3840, 750 frames, 12.508644 seconds, and 82946352 bytes. A full FFmpeg decode
using `-c:v av1_cuvid -xerror` completed with all 750 frames and exit zero. The
installed software `libaom-av1` decoder rejected the bitstream; that decoder's
failure must not be confused with the successful hardware decoding result.

The raw bundle is `build/nvidia-capture/20260905T190840891Z-4bc9b278/`. The file is
`C:\Users\home\Videos\NVIDIA\imasscprism.exe\imasscprism.exe 2026.09.06 - 03.10.34.57.mp4`.
The automatic after-snapshot happened at debugger detachment, before recording
ended; the save/decode results above were verified afterward against the live
log and saved file. There was no first-grab invalidation in this recording.
Teardown logged some unload/worker errors after the file was finalized, but
reported successful capture-buffer destruction and zero unreleased NvFBC objects.

This is evidence that correcting the allocation inputs enables the failing
configuration to record. It is not a permanent fix or an explanation of why the
installed ReShade stack selects this inadequate path. The session was destroyed
at 03:10:47.983; no debugger remains attached. A same-settings, fresh-session
control without the override was run next. No DLL was rebuilt or deployed.

At 03:13:15.808 the control again requested 2160x3840 input/output for the same
game PID 75060. No debugger was attached and no override was applied. A fresh
NvFBC session was created; allocation returned status zero at 03:13:16.623, but
the first grab invalidated at 03:13:16.626 and repeated until capture stopped.
The user confirmed immediate failure. The read-only snapshot
`build/nvidia-capture/20260905T191407350Z-66ae31c5/before/` preserves this log and
the preceding successful recording's completion.

Together with the earlier direct capacity comparison, this failure/success/failure
sequence strongly supports insufficient allocation as the actionable cause of
the observed capture rejection. The follow-up control did not resample the private
driver capacity/status fields, so its exact byte budget is not a new measurement.
The temporary experiment is complete; a maintainable fix still needs to arrange
adequate allocation without a one-shot debugger or bypassing safety checks.

### Working comparison

The first-grab trace at 01:54:54.133 captured **1440x2160**, not the requested
1440x2560. It had `flag14=0`, incoming status zero, stored maxima 2560x1440 and
null plugin. The corresponding recording saved 7258 frames / 121203 ms at
01:56:55. A successful frame can therefore exceed the stored height alone;
neither the stored pair nor absent plugin is sufficient to explain failure.
It still fits the candidate byte budget, unlike the failed 2160x3840 frame.

### Failing comparison

At 00:36:40.879 UTC+8, the one-shot breakpoint captured the first invalidation
for a 2160x3840 game frame. CDB reported `NVFBC_TRACE_COMPLETE`, detached, and
exited successfully; the capture container and game remained running. A second
recording attempt at 00:36:56 also failed in the capture logs, after detachment;
it was not a second debugger sample.

| Captured field | Value |
| --- | --- |
| Frame | 2160x3840 |
| Stored maximum | 2560x1440 |
| `flag14` | 1 |
| `internal24_before` | `0xFBCE0033` |
| `internal24_now` | 0 |
| Optional max-update `plugin` | null |

The installed DLL's status-to-string routine maps `0xFBCE0033` to
`NVFBC_DRV_ERR_GRAB_RESOLUTION_CHANGED`. This was decoded from its assembly and
PE data, not inferred from a public SDK enum: RVA `0x1C3AA` subtracts `0xFBCE0025`,
the resulting index 14 selects byte 8 at `0x1C5A8+14`, and jump table
`0x1C530+8*4` selects `0x1C414`, returning the string at `0x1814F0`.

`CheckGrabInfo` saves the incoming status at `0x2AF6F`; its path can subsequently
clear the frame-info status at `0x2AF86`. Thus the zero current value does not
mean the incoming driver status was success. With the observed nonzero flag,
oversized height and null plugin, the optional max-update call at `0x2AFE3` is
skipped and the session is invalidated. This confirms the immediate failure
path, not why the driver reports a resolution change with the installed ReShade
stack. It does not establish an allocation failure or a universal 1440p limit;
the previously successful 1440x2560 case still needs to be accounted for.

The current game configuration had `3DResolutionScale: 1.0`, unlike the earlier
1.5x inspection. No game settings or DLLs were changed by the trace. Raw evidence
is local and ignored under
`build/nvidia-capture/20260905T163528844Z-2faf7cef/`; its automatic after-snapshot
covers the first attempt, while the second attempt was inspected in the live log.

Next analysis: trace where the resolution-change status and capture maxima
originate, comparing an otherwise identical known-working capture. Correlate
this state with the saved capture and UI-redirection
timeline. If no hit occurs, or the driver status does not explain the trigger,
trace D3D12 present/resource lifecycle, window/output association and add-on
interactions in the game as a separate experiment. Do not patch a
return value to bypass invalidation: the capture object may no longer be usable.

Command references: [CDB options](https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/cdb-command-line-options),
[hardware breakpoints](https://learn.microsoft.com/en-us/windows-hardware/drivers/debuggercmds/ba--break-on-access-),
[handled detach](https://learn.microsoft.com/en-us/windows-hardware/drivers/debuggercmds/-detach--detach-from-process-),
[script files](https://learn.microsoft.com/en-us/windows-hardware/drivers/debuggercmds/-----------------------a---run-script-file-).
