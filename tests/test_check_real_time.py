"""The check for real time in the tests (check_real_time.py).

    python3 test_check_real_time.py
"""

import unittest

import check_real_time


def lines(text):
    return [line for line, _ in check_real_time.faults(text)]


class RealTime(unittest.TestCase):
    def test_finds(self):
        for code in ("std::this_thread::sleep_for(x);", "std::this_thread::sleep_until(x);", "usleep(5);", "::sleep(1);",
                     "nanosleep(&t, nullptr);", "auto t = std::chrono::steady_clock::now();", "using C = std::chrono::system_clock;",
                     "high_resolution_clock::now();", "gettimeofday(&t, nullptr);", "clock_gettime(CLOCK_MONOTONIC, &t);",
                     "const int64_t t0 = real_ms();", "steady_ms();", "pause_ms(5);", "vTaskDelay(5);"):
            self.assertEqual(lines("int a;\n" + code), [2], code)

    def test_says_what_to_use(self):
        self.assertIn("until()", check_real_time.faults("usleep(5);")[0][1])
        self.assertIn("clock of the test", check_real_time.faults("steady_ms();")[0][1])

    def test_leaves_the_rest(self):
        for code in ("// usleep(5) would be wrong", "int a;  // not the steady_clock", "script.sleep(5);", "void sleep(int ms) override;",
                     "sleepy(5);", "now_ms();"):
            self.assertEqual(lines(code), [], code)

    def test_a_reason_allows_it(self):
        self.assertEqual(lines("usleep(5);  // real time: a slow speaker"), [])
        self.assertEqual(lines("// real time: a slow speaker\nusleep(5);\nusleep(6);"), [3])

    def test_a_reason_for_a_block(self):
        block = "  // real time: it measures\n  void f() {\n    usleep(5);\n    if (a) {\n      usleep(5);\n    }\n  }\n  usleep(6);"
        self.assertEqual(lines(block), [8])
        self.assertEqual(lines("// real time: no\nnamespace {\nusleep(5);\n}"), [3])

    def test_no_reason(self):
        self.assertEqual(lines("// real time:\nusleep(5);"), [1, 2])
        self.assertEqual(lines("usleep(5);  // real time:  "), [1, 1])

    def test_looks_at_every_folder(self):
        names = {p.name for p in check_real_time.files()}
        self.assertLessEqual({"test_controller.cpp", "check.h", "ui_test.cpp", "commands.cpp", "fake_network.cpp"}, names)


if __name__ == "__main__":
    unittest.main()
