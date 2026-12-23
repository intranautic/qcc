import os
import sys
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, "tools"))

import fuzz_generator  # noqa: E402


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
        for index in range(8):
            valid = generator.valid_case(index)
            invalid = generator.invalid_case(index, valid.source)
            self.assertEqual(invalid.kind, "invalid")
            self.assertTrue(invalid.category)
            self.assertGreater(len(invalid.source), 0)
            self.assertNotEqual(invalid.source, valid.source)


if __name__ == "__main__":
    unittest.main()
