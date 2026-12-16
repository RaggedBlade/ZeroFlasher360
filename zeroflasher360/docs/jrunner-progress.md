<!-- SPDX-License-Identifier: GPL-2.0-only -->

# J-Runner write timing

**Write → J-Runner to console** is experimental. At **Allow PC writes?**, check the verified SD backup filename and choose **Enable** or **Cancel**. Keep a verified original backup, retain the undo journal and independently compare the whole programmed image before booting. Windows driver timing and writes to a physical console still require validation.

> [!WARNING]
> **A passing read test cannot guarantee a timely write.** With the 250 kHz software fallback, the estimated read delays for the first write to a 256- or 512-page NAND block are about 38 or 75 seconds. Both exceed the Flipper’s 12-second deadline for a single USB write. Avoid live PC writes under these conditions. See the [timing model](picoflasher-parity.md#deliberate-differences-and-limits).

## What the PC expects

ZeroFlasher360 reports PicoFlasher protocol v5. The following differences come from source review. Windows and live console testing are still pending.

| J-Runner client | Writes | Status timeout |
| --- | --- | --- |
| [V3.4.0-r8](https://github.com/J-Runner-With-Extras/J-Runner-with-Extras/blob/V3.4.0-r8/J-Runner/Classes/PicoFlasher.cs#L690-L745) | Streams NAND or eMMC writes starting at zero. Other starting addresses use individual commands. | Uses [five-second serial timeouts](https://github.com/J-Runner-With-Extras/J-Runner-with-Extras/blob/V3.4.0-r8/J-Runner/Classes/PicoFlasher.cs#L343-L346). A [timed-out read raises an error](https://github.com/J-Runner-With-Extras/J-Runner-with-Extras/blob/V3.4.0-r8/J-Runner/Classes/PicoFlasher.cs#L243-L263). |
| [Earlier revision `24083e4`](https://github.com/Octal450/J-Runner-with-Extras/blob/24083e41e95dcdf8c09b8311cc5e595757cd7416/J-Runner/Classes/PicoFlasher.cs#L352-L368) | Waits for a four-byte status after each page or sector. | Can interpret an incomplete reply as zero and report success after a timeout. |

**Write → J-Runner to SD** accepts only individual commands. It rejects r8’s full write stream. [Copy the complete BIN to microSD](../README.md#capture-a-full-image-from-j-runner) instead.

For live console writes, the Flipper performs extra checks. The first write to a NAND block takes extra time because the app captures the original block, saves it to microSD, checks the saved record against the console and verifies the erase. It uses a temporary whole-record buffer when available and smaller batches when memory is tight.

## What the Flipper sends

**Streamed console writes** return one final status after the host’s one-byte trailer, or an earlier error. The Flipper sends no timed partial replies on this path. The individual-command deadline does not apply to a stream. A slow operation can still exceed the PC’s timeout.

For **individual console writes and erases**, the app can send one leading zero byte at each of 3, 6 and 9 seconds while work continues. The last byte determines success or failure. The app completes a success reply only after verification. At the 12-second work deadline, it attempts to return an error, requests cancellation and ends the session. These intervals cannot guarantee that the host receives each byte on time.

A timeout leaves the result uncertain. If the connection drops, the deadline expires or you press Back, a page already in progress can still finish. Wait for the app to stop and compare the console contents before deciding whether to recover or retry. Keep the journal even if the PC reports success.

The [developer utility](../tools/zeroflasher360.py) uses the same USB session. Its default 180-second host timeout cannot extend the Flipper’s 12-second deadline for individual writes and erases.

## Check the result before booting

Preserve the verified backup and receipt, all `.undo` journals, matching `.undo.state` files and the hidden `.usb-sequence` file. Read the entire intended range back from the console into a separate file and compare it with the intended image, including spare bytes for NAND. A read from **SD to J-Runner** only copies the saved file. If the result differs, keep the console off and review **Settings → Recovery → Check PC write**.

[Recover PC writes](../README.md#recover-pc-writes) · [Trinity setup and recovery steps](trinity-jrunner.md)
