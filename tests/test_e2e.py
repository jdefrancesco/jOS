#!/usr/bin/env python3
"""End-to-end tests: boot jOS in QEMU and drive the shell.

Run with `make test-e2e` (builds the image first). Uses JOS_IMAGE and
QEMU_CPU from the environment when set.
"""
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from qemu_vm import PROMPT, QemuVM  # noqa: E402

IMAGE = os.environ.get("JOS_IMAGE", os.path.join(os.path.dirname(__file__), "..", "build", "jos.img"))
CPU = os.environ.get("QEMU_CPU", "qemu64,+pdpe1gb")
BOOT_TIMEOUT_S = 20.0
REPEATED_RUNS = 25  # well past NUM_PROC, so leaked processes would show up
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
# Every file on the disk, in the order the Makefile adds them.
DISK_FILES = ["KERNEL.BIN", "INIT", "SH", "LS", "TOTALMEM", "PROCTEST", "ECHO", "CAT", "PS", "RM",
              "FILETEST", "MEMTEST", "CLEAR", "SHUTDOWN", "MOTD.TXT"]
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
FILETEST_OUTPUT = [
    "console: ok",
    "create: ok",
    "write: ok",
    "read back: ok",
    "fork shares the position: ok",
    "create empties an open file: ok",
    "remove: ok",
    "bad requests: ok",
    "create needs a free fd: ok",
]
MEMTEST_OUTPUT = [
    "bss is zeroed: ok",
    "data is initialized: ok",
    "fork copies memory: ok",
    "guard page faults: ok",
    "stack overflow faults: ok",
    "system calls reject the gap: ok",
    "fork fails cleanly: ok",
    "nothing leaks: ok",
]
# The kernel's report of a child memtest kills on purpose with a page fault.
FAULT_REPORT = "[Usermode] TrapNo: 14"
MAX_ARGS = 16  # EXEC_MAX_ARGS in exec_args.h
LS_NAME_WIDTH = 14  # NAME_COLUMN_WIDTH in user/ls/main.c
SECTOR_SIZE = 512
MBR_PART0 = 0x1BE
FSCK = shutil.which("fsck_msdos") or shutil.which("fsck.fat")
with open(os.path.join(ROOT, "rootfs", "motd.txt"), encoding="ascii") as motd_file:
    MOTD = motd_file.read().splitlines()


def boot(memory_mb: int = 1024, cpu: str = CPU, acpi: bool = True) -> QemuVM:
    return QemuVM(IMAGE, memory_mb=memory_mb, cpu=cpu, acpi=acpi)


def check_memtest(test: unittest.TestCase, vm: QemuVM) -> None:
    """Run memtest: every check passes, and its two faulting children are reported."""
    output = vm.run_command("memtest")
    kernel_lines = [line for line in output if line.startswith(("[Usermode]", "RIP:"))]
    test.assertEqual([line for line in output if line not in kernel_lines], MEMTEST_OUTPUT)
    test.assertEqual([line for line in kernel_lines if line.startswith("[Usermode]")],
                     [FAULT_REPORT, FAULT_REPORT])


def read_partition(image: str) -> bytes:
    """The FAT16 partition, from the first MBR entry."""
    with open(image, "rb") as fh:
        data = fh.read()
    lba, sectors = struct.unpack_from("<II", data, MBR_PART0 + 8)
    return data[lba * SECTOR_SIZE:(lba + sectors) * SECTOR_SIZE]


def fat_copies(partition: bytes) -> list[bytes]:
    bytes_per_sector, _, reserved, fat_count = struct.unpack_from("<HBHB", partition, 11)
    (sectors_per_fat,) = struct.unpack_from("<H", partition, 22)
    size = sectors_per_fat * bytes_per_sector
    start = reserved * bytes_per_sector
    return [partition[start + i * size:start + (i + 1) * size] for i in range(fat_count)]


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

    # Tests that make files remove them again, so `ls` sees the disk as built.
    def test_redirect_sends_output_to_a_new_file(self) -> None:
        self.addCleanup(self.vm.run_command, "rm out.txt")
        self.assertEqual(self.vm.run_command("echo hello file > out.txt"), [])
        self.assertEqual(self.vm.run_command("cat out.txt"), ["hello file"])
        self.assertIn(f"{'OUT.TXT':<{LS_NAME_WIDTH}}11", self.vm.run_command("ls"))

    def test_redirect_replaces_what_the_file_held(self) -> None:
        self.addCleanup(self.vm.run_command, "rm out.txt")
        self.vm.run_command("cat motd.txt motd.txt >out.txt")
        self.assertEqual(self.vm.run_command("cat out.txt"), MOTD + MOTD)
        self.vm.run_command("echo short > out.txt")
        self.assertEqual(self.vm.run_command("cat out.txt"), ["short"])
        self.assertEqual(self.vm.run_command("> out.txt"), [])  # no command: just empty it
        self.assertIn(f"{'OUT.TXT':<{LS_NAME_WIDTH}}0", self.vm.run_command("ls"))

    def test_errors_still_reach_the_screen_when_output_is_redirected(self) -> None:
        self.addCleanup(self.vm.run_command, "rm out.txt")
        self.assertEqual(self.vm.run_command("cat nofile.txt motd.txt > out.txt"),
                         ["cat: nofile.txt: no such file"])
        self.assertEqual(self.vm.run_command("cat out.txt"), MOTD)

    def test_redirect_needs_one_file_name(self) -> None:
        self.assertEqual(self.vm.run_command("echo hi >"), ["[ERROR] > needs a file name"])
        self.assertEqual(self.vm.run_command("echo $?"), ["1"])
        self.assertEqual(self.vm.run_command("echo hi > a.txt > b.txt"),
                         ["[ERROR] only one > per command"])

    def test_redirect_reports_a_file_it_cannot_create(self) -> None:
        self.assertEqual(self.vm.run_command("echo hi > toolongname.txt"),
                         ["[ERROR] toolongname.txt: cannot create"])
        self.assertEqual(self.vm.run_command("echo $?"), ["1"])

    def test_rm_removes_files_and_reports_missing_ones(self) -> None:
        self.vm.run_command("echo bye > gone.txt")
        self.assertEqual(self.vm.run_command("rm gone.txt nofile.txt"),
                         ["rm: nofile.txt: cannot remove"])
        self.assertEqual(self.vm.run_command("echo $?"), ["1"])
        self.assertEqual(self.vm.run_command("cat gone.txt"), ["cat: gone.txt: no such file"])
        self.assertEqual(self.vm.run_command("rm"), ["usage: rm FILE..."])

    def test_file_system_calls(self) -> None:
        self.assertEqual(self.vm.run_command("filetest"), FILETEST_OUTPUT)

    def test_process_memory(self) -> None:
        check_memtest(self, self.vm)


class ConsoleTest(unittest.TestCase):
    """Tests that wipe the screen, on a VM of their own so ShellTest's screen stays."""

    def test_clear_empties_the_screen(self) -> None:
        with boot() as vm:
            vm.wait_for_prompt(timeout=BOOT_TIMEOUT_S)
            self.assertEqual(vm.run_command("echo before"), ["before"])
            self.assertEqual(vm.run_command("clear"), [])
            self.assertEqual(vm.screen_lines(), [PROMPT])
            # Output carries on from the top-left corner.
            self.assertEqual(vm.run_command("echo after"), ["after"])
            self.assertEqual(vm.screen_lines(), [f"{PROMPT} echo after", "after", PROMPT])

    def test_clear_into_a_file_stores_the_form_feed(self) -> None:
        with boot() as vm:
            vm.wait_for_prompt(timeout=BOOT_TIMEOUT_S)
            self.assertEqual(vm.run_command("clear > ff.txt"), [])
            self.assertIn(f"{'FF.TXT':<{LS_NAME_WIDTH}}1", vm.run_command("ls"))
            self.assertEqual(vm.run_command("cat ff.txt"), [])
            self.assertEqual(vm.screen_lines(), [PROMPT])


class PowerTest(unittest.TestCase):
    """Tests that end the VM, so each boots its own."""

    def test_shutdown_powers_the_machine_off(self) -> None:
        with boot() as vm:
            vm.wait_for_prompt(timeout=BOOT_TIMEOUT_S)
            vm.type("shutdown\n")
            self.assertEqual(vm.wait_for_shutdown(), "guest-shutdown")

    def test_shutdown_reports_a_machine_it_cannot_power_off(self) -> None:
        with boot(acpi=False) as vm:
            vm.wait_for_prompt(timeout=BOOT_TIMEOUT_S)
            self.assertEqual(vm.run_command("shutdown"),
                             ["shutdown: this machine cannot be powered off"])
            self.assertEqual(vm.run_command("echo $?"), ["1"])
            self.assertEqual(vm.run_command("echo still running"), ["still running"])


class BootEnvironmentTest(unittest.TestCase):
    def test_runs_in_the_least_ram_qemu_boots_with(self) -> None:
        # 3 MiB leaves under 1 MiB above the kernel: room for a few
        # processes, so memtest's fork check runs out of memory, not slots.
        with boot(memory_mb=3) as vm:
            vm.wait_for_prompt(timeout=BOOT_TIMEOUT_S)
            self.assertEqual(vm.run_command("totalmem"), ["Total memory: 2MB"])
            check_memtest(self, vm)
            self.assertEqual(vm.run_command("cat motd.txt"), MOTD)

    def test_loader_reports_missing_cpu_features(self) -> None:
        with boot(cpu="qemu64") as vm:
            vm.wait_for("jOS loader: CPU lacks long mode or 1 GiB pages", timeout=BOOT_TIMEOUT_S)


class WritableDiskTest(unittest.TestCase):
    """Boots a copy of the image and keeps what the guest writes to it."""

    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="jos-disk-")
        self.addCleanup(tmp.cleanup)
        self.tmp = tmp.name
        self.image = os.path.join(tmp.name, "jos.img")
        shutil.copyfile(IMAGE, self.image)

    def boot_copy(self) -> QemuVM:
        return QemuVM(self.image, cpu=CPU, snapshot=False)

    def test_files_written_in_the_shell_survive_a_reboot(self) -> None:
        with self.boot_copy() as vm:
            vm.wait_for_prompt(timeout=BOOT_TIMEOUT_S)
            vm.run_command("echo kept across reboots > keep.txt")
            vm.run_command("echo short lived > gone.txt")
            vm.run_command("rm gone.txt")
        with self.boot_copy() as vm:
            vm.wait_for_prompt(timeout=BOOT_TIMEOUT_S)
            self.assertEqual(vm.run_command("cat keep.txt"), ["kept across reboots"])
            self.assertEqual(vm.run_command("cat gone.txt"), ["cat: gone.txt: no such file"])

    def test_the_disk_is_consistent_after_writing(self) -> None:
        with self.boot_copy() as vm:
            vm.wait_for_prompt(timeout=BOOT_TIMEOUT_S)
            self.assertEqual(vm.run_command("filetest"), FILETEST_OUTPUT)
            vm.run_command("cat motd.txt motd.txt > two.txt")
            vm.run_command("echo one > one.txt")
            vm.run_command("rm one.txt")
        partition = read_partition(self.image)
        copies = fat_copies(partition)
        self.assertTrue(all(copy == copies[0] for copy in copies[1:]), "the FAT copies differ")
        if FSCK is None:
            self.skipTest("FAT copies match; no fsck_msdos or fsck.fat for the full check")
        path = os.path.join(self.tmp, "partition.img")
        with open(path, "wb") as fh:
            fh.write(partition)
        result = subprocess.run([FSCK, "-n", path], capture_output=True, text=True, check=False)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    if not os.path.exists(IMAGE):
        sys.exit(f"{IMAGE} not found; run `make` first")
    unittest.main(verbosity=2)
