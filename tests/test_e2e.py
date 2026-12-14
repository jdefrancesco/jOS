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
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
# Every file on the disk, in the order the Makefile adds them.
DISK_FILES = ["KERNEL.BIN", "INIT", "SH", "LS", "TOTALMEM", "PROCTEST", "ECHO", "CAT", "PS", "MOTD.TXT"]
PROCTEST_OUTPUT = [
    "exec too many args: -1",
    "exec args too long: -1",
    "exec bad argv: -1",
    "exec bad arg: -1",
    "exit status: ok",
    "wait bad status: ok",
    "wait init: -1",
    "fork: ok",
]
MAX_ARGS = 16  # EXEC_MAX_ARGS in exec_args.h
with open(os.path.join(ROOT, "rootfs", "motd.txt"), encoding="ascii") as motd_file:
    MOTD = motd_file.read().splitlines()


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

    def test_boot_mounts_the_ata_disk_and_starts_shell(self) -> None:
        screen = self.vm.screen_text()
        self.assertIn("File system: FAT16 on ATA disk", screen)
        self.assertIn(PROMPT, screen)

    def test_ls_lists_every_file_on_the_disk(self) -> None:
        output = self.vm.run_command("ls")
        names = [line.split()[0] for line in output[1:-1]]
        self.assertEqual(names, DISK_FILES)
        self.assertEqual(output[-1], f"{len(DISK_FILES)} file(s)")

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
        self.assertIn("wait init: -1", self.vm.run_command("proctest"))

    def test_exec_rejects_bad_argument_lists(self) -> None:
        self.assertEqual(self.vm.run_command("proctest")[:4], PROCTEST_OUTPUT[:4])

    def test_wait_returns_the_childs_exit_status(self) -> None:
        output = self.vm.run_command("proctest")
        self.assertIn("exit status: ok", output)  # child exits with getpid()
        self.assertIn("wait bad status: ok", output)

    def test_orphaned_children_are_reaped(self) -> None:
        # Each run leaves a child that exits after its parent; leaked ones
        # would fill the process table and make fork fail.
        for _ in range(REPEATED_RUNS):
            self.assertEqual(self.vm.run_command("proctest"), PROCTEST_OUTPUT)

    def test_echo_prints_its_arguments(self) -> None:
        self.assertEqual(self.vm.run_command("echo hello   jOS  world"), ["hello jOS world"])

    def test_echo_without_arguments_prints_an_empty_line(self) -> None:
        self.assertEqual(self.vm.run_command("echo"), [""])

    def test_programs_get_their_name_as_argv0(self) -> None:
        self.assertEqual(self.vm.run_command("CAT"), ["usage: CAT FILE..."])

    def test_cat_prints_each_file(self) -> None:
        self.assertEqual(self.vm.run_command("cat motd.txt MOTD.TXT"), MOTD + MOTD)

    def test_cat_reports_missing_files_and_carries_on(self) -> None:
        self.assertEqual(
            self.vm.run_command("cat nofile.txt motd.txt"),
            ["cat: nofile.txt: no such file", *MOTD],
        )

    def test_a_program_can_take_the_maximum_arguments(self) -> None:
        words = " ".join(str(i) for i in range(MAX_ARGS - 1))  # plus argv[0]
        self.assertEqual(self.vm.run_command(f"echo {words}"), [words])

    def test_a_faulting_program_exits_with_128_plus_the_vector(self) -> None:
        output = self.vm.run_command("proctest fault")
        self.assertIn("[Usermode] TrapNo: 14", output)  # page fault
        self.assertEqual(output[-1], f"fault status: {128 + 14}")

    def test_status_of_the_last_command(self) -> None:
        self.vm.run_command("echo hi")
        self.assertEqual(self.vm.run_command("echo $?"), ["0"])
        self.vm.run_command("cat nofile.txt")
        self.assertEqual(self.vm.run_command("echo $? $?"), ["1 1"])
        self.vm.run_command("nosuchcmd")
        self.assertEqual(self.vm.run_command("echo $?"), ["127"])

    def test_ps_lists_the_running_processes(self) -> None:
        output = self.vm.run_command("ps")
        self.assertEqual(output[0].split(), ["PID", "PPID", "S", "NAME"])
        rows = {row[3]: row for row in (line.split() for line in output[1:])}
        self.assertEqual(rows["idle"][:2], ["0", "-"])
        self.assertEqual(rows["init"][:2], ["1", "-"])
        shell_pid = rows["sh"][0]
        self.assertEqual(rows["sh"][1], "1")
        self.assertEqual(rows["ps"][1:3], [shell_pid, "R"])
        # init and sh are waiting, or ready to run if the timer switched to
        # ps before the shell got to waitu() after fork.
        self.assertIn(rows["init"][2], ("S", "R"))
        self.assertIn(rows["sh"][2], ("S", "R"))

    def test_too_many_arguments_are_rejected(self) -> None:
        words = " ".join(str(i) for i in range(MAX_ARGS))
        self.assertEqual(
            self.vm.run_command(f"echo {words}"),
            [f"[ERROR] too many arguments (max {MAX_ARGS})"],
        )


class BootEnvironmentTest(unittest.TestCase):
    def test_boots_with_little_ram(self) -> None:
        with boot(memory_mb=64) as vm:
            vm.wait_for_prompt(timeout=BOOT_TIMEOUT_S)
            self.assertEqual(vm.run_command("totalmem"), ["Total memory: 63MB"])

    def test_kernel_reports_too_little_ram_to_start_init(self) -> None:
        with boot(memory_mb=16) as vm:
            vm.wait_for("[FATAL] Not enough memory to start INIT", timeout=BOOT_TIMEOUT_S)

    def test_kernel_reports_too_little_ram_for_its_page_tables(self) -> None:
        with boot(memory_mb=8) as vm:
            vm.wait_for("[FATAL] Not enough memory for the kernel page tables",
                        timeout=BOOT_TIMEOUT_S)

    def test_loader_reports_missing_cpu_features(self) -> None:
        with boot(cpu="qemu64") as vm:
            vm.wait_for("jOS loader: CPU lacks long mode or 1 GiB pages", timeout=BOOT_TIMEOUT_S)


if __name__ == "__main__":
    if not os.path.exists(IMAGE):
        sys.exit(f"{IMAGE} not found; run `make` first")
    unittest.main(verbosity=2)
