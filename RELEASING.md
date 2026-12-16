<!-- SPDX-License-Identifier: GPL-2.0-only -->

# Prepare a ZeroFlasher360 release

## Local checks

Keep ZeroFlasher360 at **0.1** for its first Flipper Lab listing. Run all commands from the Git repository root unless stated otherwise. The root `application.fam` builds the app with its shared `app/` sources.

1. Run `python3 zeroflasher360/tests/run_tests.py` on `dev`. Use Python 3, `nm` and a C11 compiler with AddressSanitizer and UndefinedBehaviorSanitizer. The test suite lives on `dev`. Check that the application, shared sources, icon and manifest match the intended `main` revision. Verify on test data that new files go to `/ext/apps_data/zeroflasher360/` and old backups, receipts and recovery files in `/ext/nand360/` remain intact.
2. Check the download URLs and manual against the proposed source revision. Include `.catalog/` with the release sources. Check `git status --short` before packaging. The packager builds committed `HEAD` and omits uncommitted changes.
3. Set up both [firmware SDKs](README.md) in separate directories. Confirm the F7 target and the firmware versions before building.

```sh
UFBT_HOME="$HOME/.ufbt-ofw" ufbt status
UFBT_HOME="$HOME/.ufbt-momentum" ufbt status
python3 zeroflasher360/tools/build_release.py
```

Use `--ofw-home` and `--momentum-home` for other SDK directories. The script builds in two clean directories and writes the following files under `dist/releases/<commit>/`. It does not deploy to a device or publish to GitHub.

| Asset | GitHub label |
| --- | --- |
| `zeroflasher360-ofw.fap` | ZeroFlasher360 · Official firmware (.fap) |
| `zeroflasher360-momentum.fap` | ZeroFlasher360 · Momentum (.fap) |
| `NOTICES.txt` | Licenses and credits |
| `SHA256SUMS.txt` | SHA-256 checksums |

From the output directory run `shasum -a 256 -c SHA256SUMS.txt`. Check that `NOTICES.txt` names the build commit and includes `picoflasher/AUTHORS`, `docs/JRunner-LICENSE.txt` and `LICENSE` from that commit.

## Flipper Lab

- Capture the app with qFlipper. Save the original 512×256 PNGs in `.catalog/screenshots/` using the names in `.catalog/manifest.yml.in`. The first image is the preview. Exclude console identifiers, keys and personal files. Keep the [catalog description](.catalog/README.md) and [changelog](.catalog/changelog.md) in the [supported Markdown subset](https://github.com/flipperdevices/flipper-application-catalog/blob/main/documentation/Manifest.md#markdown-support).
- In a local [Apps Catalog](https://github.com/flipperdevices/flipper-application-catalog) checkout, create `applications/GPIO/zeroflasher360/manifest.yml` from `.catalog/manifest.yml.in`. Replace `${RELEASE_COMMIT}` with the full 40-character source commit ID. Omit `subdir` so the bundler includes the root manifest and both source folders. For a local rehearsal, point only the temporary manifest at a local Git snapshot. The public manifest must point to the approved GitHub commit.
- Follow the [validation setup](https://github.com/flipperdevices/flipper-application-catalog/blob/main/documentation/Manifest.md#validating-manifest) with the current official release SDK. Run the following from the catalog root. Repeat against the published source before submitting.

```sh
python3 tools/bundle.py --nolint applications/GPIO/zeroflasher360/manifest.yml bundle.zip
```

## Publication after approval

Obtain approval before pushing source, changing release assets or submitting the catalog pull request.

1. Record the existing 0.1 release asset names and IDs and preserve local copies for rollback. Check the approved source commit against `NOTICES.txt`. If the existing tag points to older code, link the exact commit archive for the new builds and identify it clearly in the release notes. Leave the tag intact.
2. Stage the four verified assets under temporary names on the 0.1 release. Download them into a clean directory under their intended final names and verify `SHA256SUMS.txt` before removing any old downloads. If verification fails, keep the existing downloads in place.
3. Remove the superseded `.fap` files from that release by their recorded IDs, replace the old notices and checksums, and give the staged files their final names and labels. Leave unrelated assets intact. Verify that only the new Official and Momentum `.fap` files remain. Download all four final assets again, verify the hashes and check the README links.
4. Link the corresponding source archive, notices, manual and wiring guide. Include firmware and API versions, the tested J-Runner versions and limits, and the experimental hardware warnings. In the catalog pull request, describe the required hardware and software, complete the author checklist and AI disclosure, and leave the reviewer checklist intact.
