<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Synthetic NAND benchmarks

These are development measurements from 2026-12-13, before the public ZeroFlasher360 0.1 release. Each row represents one run on a Momentum Flipper Zero with real USB and microSD. The test used a separate, internal NAND simulator with no GPIO or artificial flash delays. No physical PicoFlasher was connected. The public build has no simulator or unprotected control mode.

The workload spans 32,768 pages of 528 bytes, including spare data, or 16.5 MiB per pass. The host compared hashes of the first read and final readback. Protected writes also verified the undo journal, the original block against a fresh read, the erase and every programmed page. The Pico-style control measured the same Flipper with these extra operations omitted in the simulator.

Reads use a stream. The [J-Runner client](https://github.com/Octal450/J-Runner-with-Extras/blob/24083e41e95dcdf8c09b8311cc5e595757cd7416/J-Runner/Classes/PicoFlasher.cs) waits for a reply after each page write. The [developer utility](../tools/zeroflasher360.py) can send 16-page batches from page zero with `--stream`. Timings exclude the automatic console speed test and the verified SD backup required by **Write → J-Runner to console**.

## Trinity image on microSD

Write time includes the journal and on-device checks for protected writes. The last column measures a write and its independent full readback together, including the intervening counter requests.

| Flipper workload | Read | Write | Readback | Write with readback |
| --- | ---: | ---: | ---: | ---: |
| Development baseline, per page | 43.59 s | 289.13 s | 42.85 s | 331.98 s |
| Tuned build, per page | 43.85 s | 282.60 s | 44.16 s | 326.77 s |
| Tuned build, v5 stream | 43.22 s | 272.27 s | 43.36 s | 315.64 s |
| Pico-style control, per page | 42.72 s | 80.85 s | 42.76 s | 123.62 s |

The per-page write improved by 6.52 seconds (2.26%). Streaming saved another 10.33 seconds in these runs. The Flipper's CPU cycle counter at 64 MHz attributed 53.27 seconds to undo hashing before tuning and 41.53 seconds on each tuned path, a 22% reduction across 41,984 calls. These are elapsed intervals, including scheduling. The emulator itself fetched 98,304 pages from microSD during each protected write. Those fetches took 114.64 seconds before tuning and 117.76 seconds on the tuned per-page run, versus 34.72 seconds for 32,768 fetches on the control. A timing gap on this model includes the cost of simulating extra reads. Card and scheduler variation mean a single run does not predict a repeatable end-to-end gain.

## SD to J-Runner

One Windows run of the original SD export took **86 seconds** for a Trinity image at a read count of one (196.5 KiB/s of payload). The 43.22-second run above used a separate simulator and a Python reader on the host. The 20.49-second run below generated data without fetching the input from SD. These runs cannot isolate the cause of the difference.

In the pinned [PicoFlasher.ReadNand](https://github.com/Octal450/J-Runner-with-Extras/blob/24083e41e95dcdf8c09b8311cc5e595757cd7416/J-Runner/Classes/PicoFlasher.cs#L736-L769), J-Runner requests one stream and reads a four-byte status followed by 528 bytes per page. The Flipper now reads consecutive pages into alternating buffers, sends each page with its own status, and carries partial USB packets across buffer boundaries. The receiver and file format are unchanged.

The app picks the largest batch that fits while reserving RAM for the worker and firmware. A full Trinity stream takes 32,768, 16,384, 8,192, 4,096 or 2,048 file reads for batches of 1, 2, 4, 8 or 16 pages respectively. Host tests verified the reassembled Trinity SHA-256 at each size. The optimized Windows transfer time is still unmeasured.

For a repeatable comparison, use the same Flipper, card, image, USB port and PC. Set J-Runner to one read. Enable detailed progress under **Settings → Preferences** or use **Diagnostics → Last transfer** after leaving USB. Record its duration and the Flipper's **Time**, **SD wait** and **Batch** at 100%. Compare the SHA-256 of each PC dump with the source. Use the median of three runs per build. A high wait percentage points to delays getting the next SD buffer ready, including worker scheduling. A low percentage leaves USB, host processing and time outside the stream to investigate.

## Benchmark the Python reader

Use the regular app under **Read → SD to J-Runner**. Select the saved dump and confirm sharing. Close J-Runner, qFlipper and other serial clients. In the app's `zeroflasher360/` directory, use Python 3 with `pyserial`. On Windows substitute `py` for `python3` and the appropriate COM number for `PORT`.

```sh
# One Trinity read with separate status and data reads plus a temporary file.
python3 tools/zeroflasher360.py --port PORT bench-read

# Compare all three modes against the same local image and save a timing report.
python3 tools/zeroflasher360.py --port PORT bench-read --mode all --reference flashdmp.bin --repeat 3 --label cable-A --report cable-A.json
```

| Mode | Host reads | Payload destination |
| --- | --- | --- |
| `bulk` | Up to 64 framed pages at once, adjustable with `--batch-pages` | Streaming SHA-256 |
| `split` | Four-byte status and separate payload per page | Streaming SHA-256 |
| `jrunner` (default) | Same split reads | Streaming SHA-256 plus a buffered temporary file in the current directory or `--disk-dir` |

Each pass requests **one stream from page zero**. Defaults are 32,768 raw NAND pages or 98,304 eMMC sectors. Use `--pages` to select another length. A local `--reference` sets the count from its exact size unless you specify a matching count. All passes must match the reference, or each other if no reference is supplied. A single pass without a reference cannot verify the source. Temporary files are checked and deleted. Use the normal two-pass `read` command for a permanent backup.

Timing starts with the stream request and includes payload hashing and any buffered output flush. Serial setup, reference hashing, temporary file readback and J-Runner's post-read processing are excluded. The default five-second serial timeout can be changed with `--timeout` before `bench-read`. Use `--progress-every 32` to approximate J-Runner's NAND update cadence. Console updates are off by default to avoid terminal timing effects. Python and the OS serial driver cannot reproduce the Windows .NET UI or driver scheduling exactly.

`--mode all` rotates the starting mode across repeats. The report records each pass, medians, platform, settings and verification outcome. It counts logical requests and pySerial reads separately. Neither measures USB packets. Use a new report name per trial. Change only one factor at a time, starting with the cable on the same PC and port. Press **Back** after the final test.

### Mac measurements with the regular Flipper app

The same Mac, cable, Momentum Flipper, microSD card and 16.5 MiB Trinity file were used for both builds. Both sessions started after a device reboot. Each row represents one pass per build in the order shown, with terminal progress disabled. All payloads matched the reference SHA-256.

| Mode | Earlier build | Buffered SD build |
| --- | ---: | ---: |
| Bulk, 64 pages | 46.74 s | 30.62 s |
| Split reads | 43.10 s | 24.71 s |
| J-Runner-style reads with file output | 40.48 s | 23.80 s |

Two additional buffered file passes with progress every 32 pages took 27.90 s and 23.77 s. These tests measure the Python client on macOS. Run order, caching and scheduling can affect individual times. They do not establish that disk output makes transfers faster or explain the Windows timing. If the Flipper reports insufficient memory for USB data, close the app and restart the device before repeating the test.

## Generated pages with zero input SD reads

| Flipper workload, v5 stream | Read | Write | Readback | Write with readback |
| --- | ---: | ---: | ---: | ---: |
| Direct receive, original hash build | 20.46 s | 170.65 s | 20.47 s | 191.13 s |
| Tuned development build | 20.49 s | 162.15 s | 20.52 s | 182.68 s |
| Pico-style control | 20.45 s | 38.07 s | 20.47 s | 58.55 s |

All three runs reported zero input file calls and transferred the complete image. This isolates the USB, CPU and real undo storage work from the SD-backed simulator. The tuned build read at 824.75 KiB/s, about 70% of the ideal USB ceiling. Its protected write reached 104.20 KiB/s, taking 4.26 times as long as the control. The control accepted 443.82 KiB/s without those protections. Only the emulator provides the control mode.

The tuned generated-image write was 8.50 seconds faster (4.98%). Of the final 162.15 seconds, the cycle counters attributed 41.56 seconds to SHA-256, 42.60 seconds to writing the journal, 13.77 seconds to reading it back and 4.05 seconds to syncs and seeks. The remaining 60.16 seconds include transport, scheduling, model checks and other work. The final run checked the whole journal against an independently reconstructed PC file. Both tuned Trinity runs used the same check separately after timing. For all three, the CLI checksum matched a reconstruction containing all 1,024 SHA-256 records. Only a read-only test on a physical harness can establish its reliable bus speed.

## Published PicoFlasher timings

The [PicoFlasher v5-rc2 announcement](https://www.reddit.com/r/360hacks/comments/1x8dald/picoflasher_v5rc2_with_improved_reliability_and/) reports best cases of 15 seconds to read and 22 seconds to write a 16 MiB NAND using its [experimental J-Runner build](https://codeberg.org/hax360/PicoFlasher/releases/tag/v5-rc2). No physical PicoFlasher was timed in this experiment. The published timings do not establish a matched Trinity, host, wiring or backup and verification workload. Even with zero GPIO delay, the Flipper control took 20.45 and 38.07 seconds. The protected write takes longer still. A matched comparison requires hardware tests.

## Changes verified

- The USB receiver delivers packets directly when the destination has room for a full 64-byte packet and no bytes are buffered. The short-tail path keeps any bytes belonging to the next command. At typical full-packet boundaries this removes 448 bytes of copying per page, or 14 MiB per image. No separate wall-time gain is attributed to copying alone.
- [The SHA-256 include](../shared/sha256.inc) limits GCC `O3` and loop unrolling to the ARM hash implementation. The algorithm, journal format and safety checks stayed the same. The pre-release Momentum FAP grew from 86,488 to 87,624 bytes. The ARM stack report for `transform` grew from 328 to 352 bytes. The minimum sampled free heap on the tuned per-page benchmark was 70,648 bytes. The emulator and production application have different memory footprints.
- The four SHA functions in the benchmark and corresponding production ARM builds matched after normalizing linker relocations.

## Physical limits

At [USB full speed](https://developerhelp.microchip.com/xwiki/bin/view/applications/usb/how-it-works/frame/) the ideal bulk budget is 19 packets of 64 bytes per millisecond, or 1,216,000 bytes/s. A streamed read transfers 532 bytes per raw page including status, requiring at least 14.34 seconds. The streamed write payload plus framing requires at least 14.23 seconds. Those bounds assume a continuously ready endpoint and ignore host turnarounds, short packets, CPU work and storage. A 12 Mbit/s line rate cannot deliver 1.5 MB/s of application data.

The modeled transaction counts give 389,021,696 SPI clocks for one full raw read and 360,316,928 for programming and erasing. Four protective reads bring a write to 1,916,403,712 clocks. The last column excludes the separate final USB readback.

| SPI clock | Minimum wire time for read | Minimum wire time for protected write |
| --- | ---: | ---: |
| 4 MHz | 97.26 s | 479.10 s |
| 8 MHz | 48.63 s | 239.55 s |
| 16 MHz | 24.31 s | 119.78 s |
| 32 MHz | 12.16 s | 59.89 s |

These wire times exclude flash busy time, command gaps, CPU, SD and USB. Independent resources can overlap, so simply adding the synthetic times to the SPI table would overstate accuracy. The [hardware SPI1 harness](wiring-spi1.svg) and a successful read-only speed qualification are required to use the fastest profiles. The 32 MHz entry is the [chip limit](https://www.st.com/resource/en/datasheet/stm32wb55rg.pdf). No physical wiring speed was qualified here.
