# a6700 Pilot Video Modes

[한국어](README.ko.md) · [Download v0.1.0-beta.1](https://github.com/hillofsky/a6700-pilot-video-modes/releases/tag/v0.1.0-beta.1)

An SD-card module for **Sony α6700 (ILCE-6700), firmware 2.00**, with **Pilot already installed**. Choose a recording mode from the camera menu, use 4K or 5.76K Open Gate on selected memory-recall positions, and switch back to Stock. The base download replaces `pilot_video_modes.so`. A separate, optional MenuUI build adds a shortcut on My Menu page 3.

## Compatibility and recording modes

Built against the Pilot ABI 2 headers at commit `a213e27`. Upstream lists Pilot v0.2.0 and MenuUI v0.2.0 as dependencies. On-camera observations below are from an NTSC α6700 running firmware 2.00. The unmodified MenuUI interface was checked against source. The final recovery build still needs an end-to-end recording test with stock MenuUI. [Upstream Video Modes](https://github.com/Himpq/Pilot/tree/a213e273a9d7b7b21e8b8c55468146e93687e85d/modules/video_modes)

| Video Mode | Output | NTSC rate in this build | Recording setup |
|---|---|---|---|
| Stock | Native | Native | Camera settings |
| 2K OpenGate | 1920 × 1280, 3:2 | 30p, 60p | XAVC S HD, 50M, 4:2:2 10-bit |
| 6K 420 | 5760 × 3240, 16:9 | 24p | XAVC HS 4K, 4:2:0 10-bit |
| 1080p (6K OS) | 1920 × 1080 from a 5952 × 3348 readout | 60p | XAVC S HD, 50M, 4:2:2 10-bit |
| 4K OpenGate | 3840 × 2560, 3:2 | 24p | XAVC HS 4K |
| 5.76K OpenGate | 5760 × 3840, 3:2 | 24p | XAVC HS 4K |

**PAL** has separate rate settings in the code. Both HD modes allow 25p/50p, and 6K 420 allows 50p. The two higher-resolution Open Gate modes require NTSC 24p in this build. PAL recording remains unverified. The table describes selectable modes and intended output. A recorded 2K OpenGate clip was checked at 1920 × 1280, 29.97 fps and 4:2:2 10-bit.

## Install or upgrade

1. Download the **video-modes** ZIP from Releases. With the camera off, put the SD card in a reader. Back up your existing `/pilot/modules.json`, `/pilot/pilot_video_modes.so` and `/pilot/modules/pilot_video_modes/` to your computer if present.
2. Copy `pilot_video_modes.so` from the ZIP into `/pilot/` on the card. Keep the filename. This replaces an existing Video Modes module in place.
3. In `/pilot/modules.json`, load `pilot_menu_ui.so` **before** `pilot_video_modes.so`. Preserve unrelated entries. A minimal example follows. Disable overlapping legacy modules such as `pilot_6k.so`, `pilot_hs6k30_6k_ddrcd_ippp.so` or `pilot_cp_6k_og.so`.
4. Safely eject the card, insert it into the powered-off camera and perform a full power cycle. Open **Setup → Operation Customize → Pilot → pilot_video_modes.so → Video Mode**. A fresh configuration starts in **Stock**. An upgrade reads the saved mode. To start an upgrade in Stock, set `mode=0` before the first boot, as described under Recovery.

```json
{
  "modules": [
    "pilot_menu_ui.so",
    "pilot_video_modes.so"
  ]
}
```

## Use the module

- **Open Gate Slots** applies to **4K and 5.76K OpenGate**. Select one MR position, any pair, or all three. Outside the selected positions the module returns to Stock. **Manual** applies the selected Open Gate mode with the Still/Movie/S&Q selector on Movie and no MR position filter.
- **MR3 workflow.** Within slot 3 the module recalls settings per video mode, including file format, frame rate and recording quality. Selecting either HD mode requests XAVC S HD 50M 4:2:2 10-bit. Selecting either higher-resolution Open Gate mode requests 24p on NTSC. Wait for the change to finish before recording.
- **Preview and playback.** When the RAW buffer needs resizing, a brief automatic Photo → Movie transition can occur with the physical selector left on Movie. The build includes 3:2 preview handling and the 4K Open Gate playback patch. Returning from MR3 Open Gate to an MR2 60p preset can take longer on the EVF than on the LCD; the module waits for buffer and display transitions to finish.
- **Optional My Menu shortcut.** Back up `/pilot/pilot_menu_ui.so`. Download the **menu-shortcut** ZIP and replace that file with the included version. On **My Menu page 3**, register Sony’s **File Format (Movie)** item. After a full power cycle, selecting that item on page 3 opens the Video Mode picker directly. With the original MenuUI, use the Pilot menu path above.

## Changes and known issues

- Fixed stale frame rates crossing between modes, including 120p carrying over into 6K 420 and 60p leaving the Open Gate frame-rate picker stuck.
- Added buffer preparation on Movie startup and recovery after a power-switch cycle. Updated MR3 → MR2 handling for EVF resets and for a 3:2 preview persisting after switching between LCD and EVF.
- Earlier NTSC builds showed corrupt frames or restarts with **1080p (6K OS) at 24p/30p**, and a reset was reported at 120p. The recovery build rejects those rates and replaces a saved 30p with 60p when applying the mode. Earlier 60p recording worked; a camera recording with this final build remains to be verified. 2K OpenGate retains its working 30p setting and also allows 60p.
- This is a **pre-release**. To report a problem, include the firmware version, NTSC/PAL setting, dial position, mode, frame rate, LCD/EVF state, and whether it happened during startup, preview, recording or playback. Review log excerpts for personal details before posting.

## Recovery or removal

- **Boot into Stock.** With the camera off, open `/pilot/modules/pilot_video_modes/config.txt` on a computer. Change only the `mode=` line to `mode=0` and preserve `slots=`. Per-mode recording settings are stored separately in `movie_rates.txt` in the same directory.
- **Disable the module before boot.** Remove only `pilot_video_modes.so` from the `modules` list in `/pilot/modules.json`, keep the JSON valid, then fully power-cycle. To roll back, restore the backed-up module, configuration and manifest. Restore the original MenuUI too if you installed the shortcut.
- **Diagnostics.** `/pilot/log.txt` records startup and module loading. `/pilot/modules/pilot_video_modes/module.log` records mode transitions. If optional modules stop loading after repeated restarts, check `/pilot/fuse.log` and the startup log for a quarantined package.

## Build and licensing

From the repository root in PowerShell, use **Zig 0.15.2** to build the AArch64 shared objects. Output goes to `build/`. The host test checks NTSC rate restrictions and recovery of older saved profiles.

```powershell
./build-windows.ps1 -Zig zig
./build-windows.ps1 -Zig zig -Module MenuShortcut
zig cc -std=c11 -Wall -Wextra -Werror tests/test-os-recovery.c -o build/test-os-recovery.exe
./build/test-os-recovery.exe
```

The integrated distribution is licensed under GPLv3. Himpq’s MIT notices are preserved for the original modules. The release tag contains the sources for both binaries. See [LICENSE](LICENSE) and [NOTICE](NOTICE.md) for credits and the exact upstream revisions.
