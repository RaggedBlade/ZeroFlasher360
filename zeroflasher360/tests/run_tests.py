#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Run ZeroFlasher360's focused host tests with address/undefined-behavior sanitizers."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

app = Path(__file__).resolve().parents[1]
workspace = app.parent
cases = {
    "optional_alloc": [workspace / "tests/test_optional_alloc.c"],
    "default_bus": [workspace / "tests/test_nand_bus.c", workspace / "app/nand_bus.c"],
    "bus": [app / "tests/test_bus.c", app / "shared/flash.c", app / "zf_transport.c", app / "tests/spi_mock.c"],
    "fast_bus": [app / "tests/test_fast_bus.c", app / "shared/flash.c", app / "zf_transport.c", app / "tests/spi_mock.c"],
    "protocol": [app / "tests/test_protocol.c", app / "zf_protocol.c"],
    "audit": [app / "tests/test_audit.c", app / "zf_audit.c"],
    "capture": [app / "tests/test_capture.c", app / "zf_capture.c",
                workspace / "app/nand_publish.c", workspace / "app/nand_sha256.c"],
    "checks": [app / "tests/test_checks.c", app / "zf_checks.c", app / "zf_probe.c",
               workspace / "app/nand_image.c", workspace / "app/nand_sha256.c"],
    "compare_detail": [app / "tests/test_compare_detail.c", app / "zf_compare.c"],
    "bench": [app / "tests/test_bench.c"],
    "state": [app / "tests/test_state.c", app / "zf_state.c",
              workspace / "app/nand_session.c", workspace / "app/nand_sha256.c",
              workspace / "app/nand_image.c"],
    "menu": [app / "tests/test_menu.c"],
    "probe": [app / "tests/test_probe.c", app / "zf_probe.c", workspace / "app/nand_image.c"],
    "import": [app / "tests/test_import.c", app / "zf_import.c", app / "zf_probe.c",
               workspace / "app/nand_image.c", workspace / "app/nand_program.c", workspace / "app/nand_sha256.c"],
    **{case: [app / f"tests/test_{case}.c", app / "zf_files.c", app / "zf_probe.c",
              workspace / "app/nand_image.c", workspace / "app/nand_program.c",
              workspace / "app/nand_session.c", workspace / "app/nand_sha256.c"]
       for case in ("files", "rename")},
    "official_storage": [app / "tests/test_official_storage.c", app / "zf_capture.c",
                         app / "zf_files.c", app / "zf_probe.c", app / "zf_import.c",
                         *(workspace / "app" / f"nand_{part}.c" for part in
                           ("publish", "image", "program", "session", "sha256"))],
    "program_adapter": [workspace / "tests/test_program_adapter.c",
                        *(workspace / "app" / ("nand_" + part + ".c") for part in
                          ("publish", "backup", "program_action", "write_record",
                           "session", "program", "image", "sha256"))],
    "workflow": [app / "tests/test_workflow.c"],
    "host": [app / "tests/test_host.c", app / "zf_host.c", workspace / "app/nand_sha256.c"],
    "image_usb": [app / "tests/test_image_usb.c", app / "zf_host.c", app / "zf_protocol.c",
                  workspace / "app/nand_sha256.c"],
    "journal_header": [app / "tests/test_journal_header.c", app / "zf_host.c", workspace / "app/nand_sha256.c"],
    "usb": [app / "tests/test_usb.c", app / "zf_usb.c", app / "zf_protocol.c", workspace / "app/nand_sha256.c"],
    "smbus": [app / "tests/test_smbus.c", app / "zf_smbus.c"],
}
with tempfile.TemporaryDirectory(prefix="zf360-tests-") as directory:
    for name, sources in cases.items():
        output = Path(directory) / name
        includes = [workspace / "tests/storage_mocks", workspace / "app"]
        if name == "program_adapter":
            includes.insert(0, workspace / "tests/handoff_mocks")
        elif name not in ("audit", "capture", "files", "rename", "official_storage", "checks", "state", "bench", "compare_detail"):
            includes.insert(0, app / "tests/stubs")
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-g",
                        *("-I" + str(path) for path in includes),
                        *(["-O2"] if name in ("capture", "program_adapter", "checks") else []),
                        *(["-DFW_ORIGIN_Official"] if name == "official_storage" else []),
                        *(["-DZF_BUS_TEST", "-DZF_TRANSPORT_TEST"] if name in ("bus", "fast_bus") else []),
                        *(["-pthread", "-include", str(app / "tests/usb_alloc_mock.h")] if name == "usb" else []),
                        *map(str, sources), "-o", str(output)], check=True)
        test_env = os.environ.copy()
        test_env.pop("ZF360_BENCH_ONLY", None)
        subprocess.run([str(output)], check=True, env=test_env)
    subprocess.run([sys.executable, str(app / "tests/bench/bench_backup.py"),
                    "--sanitize", "--publication-buffer", "4096", "--output",
                    str(Path(directory) / "backup-batch.json")], check=True)
    subprocess.run([sys.executable, str(app / "tests/bench/bench_publish.py"),
                    "--sanitize", "--output",
                    str(Path(directory) / "publish-batch.json")], check=True)
    subprocess.run([sys.executable, str(app / "tests/bench/bench_local_compare.py"),
                    "--sanitize", "--output",
                    str(Path(directory) / "local-compare.json")], check=True)
    subprocess.run([sys.executable, str(app / "tests/bench/bench_undo.py"),
                    "--sanitize", "--output",
                    str(Path(directory) / "undo-io.json")], check=True)
    subprocess.run([sys.executable, str(app / "tests/bench/bench_recovery_copy.py"),
                    "--sanitize", "--output",
                    str(Path(directory) / "recovery-copy.json")], check=True)
    subprocess.run([sys.executable, str(app / "tests/bench/bench_journal_buffer.py"),
                    "--sanitize", "--output",
                    str(Path(directory) / "journal-buffer.json")], check=True)
subprocess.run([sys.executable, str(app / "tests/test_pc.py")], check=True)
