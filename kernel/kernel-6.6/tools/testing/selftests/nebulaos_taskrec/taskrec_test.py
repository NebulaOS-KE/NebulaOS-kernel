#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Execute actual recorder C against host stubs; no hardware qualification."""

from pathlib import Path
import os
import re
import shlex
import struct
import subprocess
import tempfile
import unittest
import zlib

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SOURCE = ROOT / "kernel/nebulaos_taskrec.c"

DRIVER = r'''
static struct task_struct task = {
	.start_boottime = (1ULL << 40) + 12345,
	.self_exec_id = (1ULL << 33) + 7,
	.pid = 3098, .tgid = 3098, .mm = (void *)1,
};
static void update(void)
{
	nebulaos_taskrec_switch_begin();
	nebulaos_taskrec_switch_end();
}
static int arm(void)
{
	const char *command = "arm fca4eb14-7881-46da-9ac9-4f3d29f17741";
	return ntr_arm_write(NULL, command, strlen(command), NULL);
}
int main(int argc, char **argv)
{
	u32 *slot = retained + NTR_HEADER_WORDS;
	struct seq_file text = {};
	test_current = &task;
	task.group_leader = &task;
	if (argc == 3 && !strcmp(argv[1], "failure")) {
		fail_stage = atoi(argv[2]);
		if (setjmp(panic_target)) {
			puts("BOOT_STOPPED");
			return 0;
		}
		if (fail_stage == 6)
			nebulaos_taskrec_reservation_result(1, NTR_PHYS, SZ_4K, -EBUSY);
		else if (fail_stage == 8)
			nebulaos_taskrec_reservation_result(2, NTR_PHYS - 4, SZ_4K, 0);
		else if (fail_stage != 9)
			nebulaos_taskrec_reservation_result(1, NTR_PHYS, SZ_4K, 0);
		if (fail_stage == 10)
			nebulaos_taskrec_reservation_result(2, NTR_PHYS + 4, SZ_4K, 0);
		if (fail_stage == 11)
			nebulaos_taskrec_reservation_result(1, NTR_PHYS, SZ_4K, 0);
		nebulaos_taskrec_boot();
		puts("UNEXPECTED_BOOT_CONTINUATION");
		return 1;
	}
	nebulaos_taskrec_reservation_result(2, NTR_PHYS - 0x151000, 0x151000, 0);
	nebulaos_taskrec_reservation_result(1, NTR_PHYS, SZ_4K, 0);
	nebulaos_taskrec_reservation_result(2, NTR_PHYS + SZ_4K, SZ_4K, 0);
	nebulaos_taskrec_boot();
	if (!strcmp(argv[1], "arm")) {
		const char *wrong = "arm e614887c-9ecd-4056-acfd-65e1b41c8c59";
		printf("%zd ", ntr_arm_write(NULL, wrong, strlen(wrong), NULL));
		printf("%d ", arm());
		printf("%d\n", arm());
		return 0;
	}
	if (arm() != 40)
		return 2;
	if (!strcmp(argv[1], "borrowed"))
		task.flags = PF_KTHREAD;
	update();
	if (!strcmp(argv[1], "exec") || !strcmp(argv[1], "terminal")) {
		nebulaos_taskrec_exec_begin();
		task.pid = task.tgid = 4001;
		task.start_boottime++;
		task.self_exec_id++;
		update();
		printf("%u ", slot[2]);
		nebulaos_taskrec_exec_end(!strcmp(argv[1], "terminal"));
		update();
		printf("%u %u %llu\n", slot[2], slot[3], task.self_exec_id);
		return 0;
	}
	if (!strcmp(argv[1], "trace")) {
		test_stores = test_completions = 0;
		update();
		printf("%u %u\n", test_stores, test_completions);
		return 0;
	}
	if (!strcmp(argv[1], "exhaust")) {
		ntr_sequence[0] = U32_MAX - 1;
		update();
		printf("%u ", slot[2]);
		update();
		update();
		printf("%u %u\n", slot[2], slot[1]);
		return 0;
	}
	if (!strcmp(argv[1], "consume")) {
		ntr_enabled = false; /* New boot's BSS, previous page unchanged. */
		ntr_arm_attempted = false;
		ntr_reserved_ok = false;
		nebulaos_taskrec_reservation_result(1, NTR_PHYS, SZ_4K, 0);
		nebulaos_taskrec_boot();
		ntr_previous_show(&text, NULL);
		printf("CURRENT_HEADER_COMMIT=%u\n%s", retained[19], text.text);
		return 0;
	}
	fwrite(retained, 1, sizeof(retained), stdout);
	return 0;
}
'''


class RecorderCTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        directory = Path(cls.temp.name)
        source = SOURCE.read_text()
        for header in re.findall(r"#include <(linux/[^>]+)>", source):
            path = directory / header
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("")
        harness = directory / "harness.c"
        harness.write_text(
            '#include "%s"\n#include "%s"\n%s' % (HERE / "shim.h", SOURCE, DRIVER))
        cls.binary = directory / "taskrec-test"
        command = shlex.split(os.environ.get("HOSTCC", "cc"))
        subprocess.run(
            [*command, "-std=gnu11", "-O2", "-Wall", "-Werror",
             "-I", str(directory), str(harness), "-o", str(cls.binary)],
            check=True)

    def run_c(self, mode, *args):
        return subprocess.run([str(self.binary), mode, *args],
                              check=True, capture_output=True).stdout

    def test_actual_payload_matches_wire_format_and_crc(self):
        image = self.run_c("record")
        self.assertEqual(len(image), 4096)
        words = struct.unpack("<1024I", image)
        self.assertEqual(words[18], zlib.crc32(image[:72]))
        self.assertEqual(image[20:36].hex(), "fca4eb14788146da9ac94f3d29f17741")
        self.assertEqual(image[36:68], b"\x12" * 32)
        slot = words[20:33]
        self.assertEqual(slot[:5], (0, 1, 1, 3098, 3098))
        self.assertEqual(slot[5] | slot[6] << 32, (1 << 40) + 12345)
        self.assertEqual(slot[9] | slot[10] << 32, (1 << 33) + 7)
        self.assertEqual(slot[11], zlib.crc32(image[80:124]))

    def test_actual_borrowed_mm_kernel_thread_is_not_stable_user(self):
        words = struct.unpack("<1024I", self.run_c("borrowed"))
        self.assertEqual(words[22], 3)

    def test_actual_exec_success_and_terminal_failure_after_scheduling(self):
        self.assertEqual(self.run_c("exec").decode().split(), ["2", "1", "4001", "8589934600"])
        self.assertEqual(self.run_c("terminal").decode().split(),
                         ["2", "4", "4001", "8589934600"])

    def test_actual_arm_refuses_wrong_boot_and_second_arm(self):
        self.assertEqual(self.run_c("arm").decode().split(), ["-22", "40", "-16"])

    def test_actual_boot_failure_paths_cannot_continue(self):
        for stage in range(1, 12):
            with self.subTest(stage=stage):
                self.assertEqual(self.run_c("failure", str(stage)), b"BOOT_STOPPED\n")

    def test_actual_previous_record_is_saved_but_never_attributed(self):
        text = self.run_c("consume").decode()
        self.assertIn("CURRENT_HEADER_COMMIT=0\n", text)
        self.assertIn("HEADER_INTEGRITY=VALID\n", text)
        self.assertIn("CPU0_RECORD_INTEGRITY=VALID", text)
        self.assertIn("pid=3098 tgid=3098", text)
        self.assertIn("RESET_ASSOCIATION=UNVERIFIED\nCPU0_USER_ASSOCIATION=UNKNOWN\n", text)

    def test_actual_store_budget_and_sequence_exhaustion(self):
        self.assertEqual(self.run_c("trace"), b"14 3\n")
        self.assertEqual(self.run_c("exhaust"), b"1 5 4294967295\n")


if __name__ == "__main__":
    unittest.main(verbosity=2)
