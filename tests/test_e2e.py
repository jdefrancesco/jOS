#!/usr/bin/env python3
"""End-to-end tests: boot jOS in QEMU and drive the shell.

Run with `make test-e2e` (builds the image first). Uses JOS_IMAGE and
QEMU_CPU from the environment when set.
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from qemu_vm import PROMPT, QemuVM  # noqa: E402

IMAGE = os.environ.get("JOS_IMAGE", os.path.join(os.path.dirname(__file__), "..", "build", "jos.img"))
CPU = os.environ.get("QEMU_CPU", "qemu64,+pdpe1gb")
BOOT_TIMEOUT_S = 20.0
REPEATED_RUNS = 25  # well past NUM_PROC, so leaked processes would show up
PROGRAMS = ["KERNEL.BIN", "INIT", "SH", "LS", "TOTALMEM", "PROCTEST"]
PROCTEST_OUTPUT = ["wait init: -1", "fork: ok"]


def boot(memory_mb: int = 1024, cpu: str = CPU) -> QemuVM:
    return QemuVM(IMAGE, memory_mb=memory_mb, cpu=cpu)


class ShellTest(unittest.TestCase):
    """One booted VM shared by the shell tests (booting takes a while)."""

    vm: QemuVM

    @classmethod
    def setUpClass(cls) -> None:
        cls.vm = boot().__enter__()
        cls.vm.wait_for_prompt(timeout=BOOT_TIMEOUT_S)

    @classmethod
    def tearDownClass(cls) -> None:
        cls.vm.__exit__(None, None, None)

    def test_boot_mounts_ramdisk_and_starts_shell(self) -> None:
        screen = self.vm.screen_text()
        self.assertIn("File system: FAT16 ramdisk", screen)
        self.assertIn(PROMPT, screen)

    def test_ls_lists_every_file_on_the_disk(self) -> None:
        output = self.vm.run_command("ls")
        names = [line.split()[0] for line in output[1:-1]]
        self.assertEqual(names, PROGRAMS)
        self.assertEqual(output[-1], f"{len(PROGRAMS)} file(s)")

    def test_totalmem_reports_ram(self) -> None:
        self.assertEqual(self.vm.run_command("totalmem"), ["Total memory: 1023MB"])

    def test_program_names_are_case_insensitive(self) -> None:
        self.assertEqual(self.vm.run_command("TotalMem"), ["Total memory: 1023MB"])

    def test_unknown_command_is_reported(self) -> None:
        self.assertEqual(self.vm.run_command("nosuchcmd"), ["[ERROR] nosuchcmd: command not found"])

    def test_help_builtin(self) -> None:
        self.assertIn("Built-ins: help, exit.", self.vm.run_command("help")[0])

    def test_empty_line_just_prompts_again(self) -> None:
        self.vm.type("   \n")
        self.assertEqual(self.vm.run_command("totalmem"), ["Total memory: 1023MB"])
        lines = self.vm.screen_lines()
        echo = lines.index(f"{PROMPT} totalmem", len(lines) - 3)
        self.assertEqual(lines[echo - 1], PROMPT)

    def test_init_restarts_the_shell_after_exit(self) -> None:
        self.assertEqual(self.vm.run_command("exit"), [])
        self.assertEqual(self.vm.run_command("totalmem"), ["Total memory: 1023MB"])

    def test_finished_processes_are_reaped(self) -> None:
        for _ in range(REPEATED_RUNS):
            self.assertEqual(self.vm.run_command("totalmem"), ["Total memory: 1023MB"])

    def test_waiting_on_a_non_child_fails_instead_of_hanging(self) -> None:
        self.assertEqual(self.vm.run_command("proctest")[0], PROCTEST_OUTPUT[0])

    def test_orphaned_children_are_reaped(self) -> None:
        # Each run leaves a child that exits after its parent; leaked ones
        # would fill the process table and make fork fail.
        for _ in range(REPEATED_RUNS):
            self.assertEqual(self.vm.run_command("proctest"), PROCTEST_OUTPUT)


class BootEnvironmentTest(unittest.TestCase):
    def test_boots_with_little_ram(self) -> None:
        with boot(memory_mb=64) as vm:
            vm.wait_for_prompt(timeout=BOOT_TIMEOUT_S)
            self.assertEqual(vm.run_command("totalmem"), ["Total memory: 63MB"])

    def test_loader_reports_missing_ram_for_ramdisk(self) -> None:
        with boot(memory_mb=16) as vm:
            vm.wait_for("jOS loader: not enough RAM for the ramdisk", timeout=BOOT_TIMEOUT_S)

    def test_loader_reports_missing_cpu_features(self) -> None:
        with boot(cpu="qemu64") as vm:
            vm.wait_for("jOS loader: CPU lacks long mode or 1 GiB pages", timeout=BOOT_TIMEOUT_S)


if __name__ == "__main__":
    if not os.path.exists(IMAGE):
        sys.exit(f"{IMAGE} not found; run `make` first")
    unittest.main(verbosity=2)
