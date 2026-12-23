import os
import subprocess
import sys
import tempfile
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, "tools"))

import fuzz_generator
import fuzz_mutations  # noqa: E402


def gcc_syntax_ok(source: str) -> bool:
    with tempfile.NamedTemporaryFile("w", suffix=".c", delete=False) as tmp:
        tmp.write(source)
        path = tmp.name
    try:
        proc = subprocess.run(
            ["gcc", "-std=c99", "-O0", "-fsyntax-only", path],
            capture_output=True,
            text=True,
            timeout=30,
        )
        return proc.returncode == 0
    finally:
        os.unlink(path)


class FuzzGeneratorTests(unittest.TestCase):
    def test_deterministic_seed_and_case(self):
        a = fuzz_generator.ProgramGenerator(1234)
        b = fuzz_generator.ProgramGenerator(1234)
        for index, category in enumerate(fuzz_generator.CATEGORIES):
            first = a.valid_case(index, category)
            second = b.valid_case(index, category)
            self.assertEqual(first.source, second.source)
            self.assertEqual(first.category, category)
            self.assertEqual(first.kind, "valid")
        other = fuzz_generator.ProgramGenerator(9999)
        differences = 0
        for index, category in enumerate(fuzz_generator.CATEGORIES):
            if other.valid_case(index, category).source != \
                    a.valid_case(index, category).source:
                differences += 1
        self.assertGreater(differences, 0)

    def test_valid_categories_cover_grammar(self):
        self.assertGreaterEqual(len(fuzz_generator.CATEGORIES), 8)
        generator = fuzz_generator.ProgramGenerator(7)
        for index, category in enumerate(fuzz_generator.CATEGORIES):
            case = generator.valid_case(index, category)
            self.assertEqual(case.kind, "valid")
            self.assertEqual(case.category, category)
            self.assertIn("int main(void)", case.source)
            self.assertGreater(len(case.source), 40)

    def test_invalid_generation(self):
        generator = fuzz_generator.ProgramGenerator(42)
        forms = set()
        for index in range(20):
            valid = generator.valid_case(index)
            invalid = generator.invalid_case(index, valid.source)
            repeat = generator.invalid_case(index, valid.source)
            self.assertEqual(invalid.source, repeat.source)
            self.assertEqual(invalid.operator, repeat.operator)
            self.assertEqual(invalid.kind, "invalid")
            self.assertTrue(invalid.category)
            self.assertTrue(invalid.tags)
            self.assertIn(invalid.operator,
                          fuzz_mutations.GUARANTEED_MALFORMED_OPERATORS)
            self.assertGreater(len(invalid.source), 0)
            self.assertNotEqual(invalid.source, valid.source)
            forms.add((invalid.operator, invalid.source))
        self.assertGreater(len(forms), 1)

    def test_invalid_cases_rejected_by_gcc_and_qcc(self):
        qcc = os.path.join(REPO, "qcc")
        if not os.path.exists(qcc):
            self.skipTest("qcc binary not built")
        generator = fuzz_generator.ProgramGenerator(4242)
        with tempfile.TemporaryDirectory() as root:
            for index in range(8):
                case = generator.invalid_case(index)
                path = os.path.join(root, "invalid%d.c" % index)
                with open(path, "w") as handle:
                    handle.write(case.source)
                gcc = subprocess.run(
                    ["gcc", "-std=c99", "-fsyntax-only", path],
                    capture_output=True, text=True, timeout=30)
                self.assertNotEqual(gcc.returncode, 0,
                                    "%s\n%s" % (case.operator, case.source))
                self.assertIn("error:", gcc.stderr)
                qcc_run = subprocess.run(
                    [qcc, "-fsyntax-only", path],
                    capture_output=True, text=True, timeout=30)
                self.assertNotEqual(qcc_run.returncode, 0,
                                    "%s\n%s" % (case.operator, case.source))
                self.assertIn("error:", qcc_run.stderr)

    def test_scoped_names_are_unique_and_compile(self):
        generator = fuzz_generator.ProgramGenerator(20261222)
        for index, category in enumerate(
                ("arithmetic", "conversions", "control_flow", "functions")):
            case = generator.valid_case(index, category)
            self.assertIn("int main(void)", case.source)
            self.assertTrue(case.tags)
            self.assertTrue(gcc_syntax_ok(case.source), case.source)

    def test_shadowed_scopes_and_deterministic_reset(self):
        generator = fuzz_generator.ProgramGenerator(20261222)
        first = generator.valid_case(3, "scopes")
        other = generator.valid_case(8, "arithmetic")
        second = generator.valid_case(3, "scopes")
        self.assertEqual(first.source, second.source)
        self.assertEqual(first.tags, second.tags)
        self.assertIn("scopes", first.tags)
        self.assertIn("{", first.source)
        self.assertNotEqual(first.source, other.source)
        control = generator.valid_case(2, "control_flow")
        self.assertIn("scopes", control.tags)

    def test_all_categories_compile_with_gcc(self):
        for seed in (20261222, 1):
            generator = fuzz_generator.ProgramGenerator(seed)
            for category in fuzz_generator.CATEGORIES:
                for index in range(3):
                    case = generator.valid_case(index, category)
                    self.assertIn("int main(void)", case.source)
                    self.assertTrue(
                        gcc_syntax_ok(case.source),
                        "seed=%s category=%s index=%s\n%s" %
                        (seed, category, index, case.source))

    def test_feature_tags_cover_advanced_families(self):
        tags = set()
        for seed in (20261222, 1):
            generator = fuzz_generator.ProgramGenerator(seed)
            for index, category in enumerate(fuzz_generator.CATEGORIES):
                tags.update(generator.valid_case(index, category).tags)
        required = {
            "arrays", "structs", "unions", "enums", "pointers",
            "function_pointers", "variadic", "designated_init",
            "macros", "recursion", "switch", "scopes", "floats", "globals",
        }
        self.assertTrue(required.issubset(tags),
                        "missing tags: %s" % sorted(required - tags))

    def test_generated_programs_run_deterministically(self):
        generator = fuzz_generator.ProgramGenerator(20261222)
        categories = fuzz_generator.CATEGORIES[:12]
        with tempfile.TemporaryDirectory() as root:
            for position, category in enumerate(categories):
                case = generator.valid_case(position, category)
                src = os.path.join(root, "case%d.c" % position)
                exe = os.path.join(root, "case%d" % position)
                with open(src, "w") as handle:
                    handle.write(case.source)
                build = subprocess.run(
                    ["gcc", "-std=c99", "-O0", src, "-o", exe],
                    capture_output=True, text=True, timeout=30)
                self.assertEqual(build.returncode, 0,
                                 "%s\n%s" % (case.source, build.stderr))
                first = subprocess.run([exe], capture_output=True, text=True,
                                       timeout=30)
                second = subprocess.run([exe], capture_output=True, text=True,
                                        timeout=30)
                self.assertEqual(first.returncode, 0,
                                 "%s\n%s" % (case.source, first.stderr))
                self.assertEqual(second.returncode, 0)
                self.assertEqual(first.stdout, second.stdout)
                self.assertNotEqual(first.stdout, "")

    def test_derive_feature_tags_from_source_snippets(self):
        self.assertEqual(
            fuzz_generator.derive_feature_tags(
                "typedef struct S { int x; } S; int main(void) { return 0; }\n"),
            ("structs",))
        self.assertEqual(
            fuzz_generator.derive_feature_tags(
                "void f(int n, ...) { va_list ap; switch (n) { default: break; } }\n"),
            ("switch", "variadic"))
        self.assertEqual(
            fuzz_generator.derive_feature_tags(
                "int a[3] = {[0] = 2}; int (*fp)(int) = 0;\n"),
            ("arrays", "designated_init", "function_pointers"))
        case = fuzz_generator.ProgramGenerator(20261222).valid_case(0, "types")
        self.assertEqual(case.tags,
                         fuzz_generator.derive_feature_tags(case.source))


if __name__ == "__main__":
    unittest.main()
