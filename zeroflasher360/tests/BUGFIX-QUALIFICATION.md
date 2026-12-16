<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Bug-fix qualification

The fixes were rechecked after the first `dev` and `main` publication. The additional recovery cases below found and closed two gaps in the published implementation. No device deployment was performed.

## Implemented changes

| Reviewed problem | Implementation |
| --- | --- |
| J-Runner capture requires a template | A separate capture target descriptor supplies one of nine supported configurations. The menu selects target and size, then creates a new file. Identification works with no source file and no bus access. |
| Truncated undo can appear complete | Both checked checkpoint slots store the latest accepted journal length and record chain before a write. Removing a byte or a whole record fails before an erase, including when either slot is damaged. |
| Replay bytes can differ after authentication | Recovery authenticates each reread NAND batch against digests from the validated record, then checks the restored record digest. eMMC reuses its authenticated buffer. |
| Wrong target can be accepted by geometry alone | eMMC checks its physical CID. NAND checks four sampled pages outside the next changing block and refreshes those samples when the block is written again. A different sample blocks recovery. Identical sampled NAND contents cannot establish unique physical identity. |
| Journal ordering can change after deletion | An independent checked sequence allocates increasing names. Newer journals must be completed before older ones. The picker suggests the newest existing journal. |
| Interrupted recovery cannot distinguish completed work | A checked replay position is saved before each changing block. Tests cancel in both the newest and oldest replayed blocks and retry. Already completed sessions report that status without claiming a new full verification. |
| Late cancellation loses backup evidence | Committed evidence survives the final callback. The UI finishes the receipt while cancellation prevents the next write. Resumable stages remain until that receipt is saved. |
| Partial Original image can be selected as a console sample | Automatic console-card selection skips conventional Original images without receipts. Files remain available for inspection. |
| Archive cleanup cannot be retried | An identical, checked archive permits retrying pending cleanup. Conflicting archives remain untouched. Backup names reserve archive sidecars too. |
| Pre-write backups have no restoration route | Verify recovery backup checks the pending or archived record and full image hash, then creates its receipt. Restoration retains the existing console checks, new backup and confirmation. |
| USB requests disappear after idle or DTR change | An empty header wait is handled separately from a partial request. New connection requests are not drained as old framing errors. |
| Unstable reads keep a qualified speed | Live-health disagreement invalidates the selected profile and requires a lower-speed qualification. Explicit retesting clears the restriction only after confirmation. |
| Grouped backup reports a link mismatch as an SD error | A result object carries distinct mismatch, bus and storage failures through grouped backups. |
| Failed verification still offers Restore | A failed-check flag disables the write action and final guard. A subsequent successful verification can clear the flag. |
| User folders are hidden | Only My consoles applies the console-group folder filter. |
| Diagram and selected wiring differ | Diagram entry uses the active transport when selected. |
| Bus faults hold resources or retry needlessly | Failed initial/configuration reads close the bus. eMMC initialization checks the latched transport error before continuing its retry loop. |
| An incomplete captured BIN can look usable | Publication retains a `.bin.part` blocker until the final file is verified. The viewer and write guard reject marked files. Empty owned receive stages are removed on cancellation. |

## Validation

The complete `zeroflasher360/tests/run_tests.py` suite passed with AddressSanitizer and UndefinedBehaviorSanitizer. It includes the existing protocol, transport, USB, menu, image, rename, storage, state, import and workflow checks, plus the added recovery and capture regressions.

- Backup checks passed 60 byte/hash cases and 1,148 injected faults.
- Publication checks passed 126 byte/hash cases, 17,427 operation faults and 4,884 cancellations.
- Comparison checks passed 60 healthy cases and 7,772 faults.
- Undo I/O passed nine independently encoded journal cases and faults, including 339 NAND replay-read faults, 39 seek faults and 196 NAND record-corruption cases.
- Additional independent cases rejected 100 corrupted NAND replay batches before the affected batch was programmed and rejected all 548 truncated lengths of a two-record eMMC log. Damaging either checkpoint copy plus losing the last complete record also stopped before mutation. A NAND write order of block 0, block 32, then block 0 recovered to the original bytes.
- Recovery copy checks passed 12 independently encoded cases and inherited fault sweeps.
- Journal buffering passed 28 independent journal cases, allocation refusal, cleanup and failure sweeps.
- USB checks include delayed first requests after 30 seconds, DTR changes, template-free capture, interrupted replies and SDK-owned teardown buffers.
- Capture profile checks cover the eight NAND configurations and the eMMC system-area profile. Full simulated capture covers 16 MiB raw NAND and the 48 MiB eMMC area. Larger-capacity values are checked without allocating a whole image in device RAM.
- Official-firmware storage checks exercise capture publication and backup renaming without SDK exclusive rename.
- Local documentation links and `git diff --check` passed.

The follow-up firmware build passed Momentum F7 API 87.1 validation. The earlier official firmware 1.5.1 build passed API 88.2 before the checkpoint follow-up. No new official firmware build or device deployment was performed. Generated compile-only packages remain under `zeroflasher360/dist/qualification/` locally.

ARM compiler stack reports measured a 3,352-byte local frame for recovery and a 720-byte witness frame. The app stack remains 8 KiB. These static reports do not measure runtime stack high-water marks or SDK service stack usage.

## Compatibility and limitations

J-Runner was checked against `reference/jrunner/J-Runner/Classes/PicoFlasher.cs` at `24083e41e95dcdf8c09b8311cc5e595757cd7416`. Its ordinary writes carry no original filename, total file length or final source digest. Capture therefore requires an explicit target size and independent comparison with the intended PC output. J-Runner and its protocol were not modified.

The bytes of each `.undo` header and record remain compatible with the independent journal encoders. Automatic recovery now additionally requires `.undo.state` and `.usb-sequence`. Legacy or missing checkpoint information cannot prove completeness. Such logs are retained and refused by automatic recovery. Use an independently verified original backup for restoration.

NAND witnesses detect changed samples, with four extra reads per captured erase block. They do not uniquely identify physical chips with identical sampled bytes. eMMC uses its CID without adding sampled sector reads. No matched PicoFlasher hardware performance claim was established.

Physical GPIO programming, power-loss durability, Windows J-Runner capture and actual device navigation still need hardware qualification. No console, NAND or Flipper files were changed during this implementation task.

## Scope of the capture tests

The simulated capture cases use individual page or sector commands. [J-Runner r8 streams full writes](../docs/jrunner-progress.md#what-the-pc-expects), which the SD capture path rejects in 0.1. These tests do not establish r8 capture compatibility.
