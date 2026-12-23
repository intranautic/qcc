import os
import random
import subprocess
import sys
import tempfile
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(REPO, "tools"))

import fuzz_mutations  # noqa: E402


VALID_SOURCE = """\
#include <stdio.h>
#define LIMIT 4
int other(int x) { return x + 1; }
int main(void) {
  int x = 3;
  int arr[3] = {1, 2, 3};
  if (x > 1 && x != 2) {
    x += arr[0];
  }
  for (int i = 0; i < 2; ++i) {
    x = x + i;
  }
  return x - 4;
}
"""

SAMPLE = (
    "#include <stdio.h>\n"
    "int main(void) {\n"
    "  /* block comment */ int x = 42; // line comment\n"
    "  const char *s = \"hi\\n\"; char c = '\\x41';\n"
    "  x >>= 2; if (x >= 0 && x != 3) { x ^= 1; }\n"
    "  return x;\n"
    "}\n"
)


def gcc_syntax_ok(source):
    tmp = tempfile.NamedTemporaryFile(
        mode="w", suffix=".c", delete=False, encoding="utf-8"
    )
    try:
        tmp.write(source)
        tmp.close()
        proc = subprocess.run(
            ["gcc", "-std=c99", "-fsyntax-only", tmp.name],
            capture_output=True,
            text=True,
            timeout=30,
        )
        return proc.returncode == 0
    finally:
        os.unlink(tmp.name)


class FuzzMutationTests(unittest.TestCase):
    def test_tokenizer_roundtrip_and_categories(self):
        tokens = fuzz_mutations.tokenize_c(SAMPLE)
        self.assertEqual("".join(tok.text for tok in tokens), SAMPLE)
        pos = 0
        for tok in tokens:
            self.assertEqual(tok.start, pos)
            self.assertEqual(tok.end, pos + len(tok.text))
            pos = tok.end
        self.assertEqual(pos, len(SAMPLE))

        by_text = {(tok.text, tok.kind) for tok in tokens}
        self.assertIn(("int", "identifier"), by_text)
        self.assertIn(("x", "identifier"), by_text)
        self.assertIn(("42", "number"), by_text)
        self.assertIn(('"hi\\n"', "string"), by_text)
        self.assertIn(("'\\x41'", "char"), by_text)
        self.assertIn((">>=", "punctuator"), by_text)
        self.assertIn(("&&", "punctuator"), by_text)
        self.assertIn(("!=", "punctuator"), by_text)
        self.assertTrue(any(tok.kind == "comment" and "block comment" in tok.text
                            for tok in tokens))
        self.assertTrue(any(tok.kind == "comment" and "line comment" in tok.text
                            for tok in tokens))
        self.assertTrue(any(tok.kind == "whitespace" for tok in tokens))

        # Content hashes are stable and accept both text and bytes.
        self.assertEqual(fuzz_mutations.content_hash("abc"),
                         fuzz_mutations.content_hash(b"abc"))
        self.assertEqual(len(fuzz_mutations.content_hash("abc")), 64)
        self.assertNotEqual(fuzz_mutations.content_hash("abc"),
                            fuzz_mutations.content_hash("abd"))

    def test_malformed_operators_are_rejected(self):
        self.assertGreaterEqual(len(fuzz_mutations.GUARANTEED_MALFORMED_OPERATORS),
                                6)
        for operator in fuzz_mutations.GUARANTEED_MALFORMED_OPERATORS:
            mutation = fuzz_mutations.apply_malformed_operator(
                VALID_SOURCE, operator
            )
            self.assertIsInstance(mutation, fuzz_mutations.Mutation)
            self.assertEqual(mutation.operator, operator)
            self.assertTrue(mutation.description)
            self.assertNotEqual(mutation.source, VALID_SOURCE)
            self.assertFalse(gcc_syntax_ok(mutation.source),
                             "operator %s produced valid C" % operator)

        first = fuzz_mutations.guaranteed_malformed(VALID_SOURCE, 123, 4)
        second = fuzz_mutations.guaranteed_malformed(VALID_SOURCE, 123, 4)
        self.assertEqual(first, second)
        seen = set()
        for seed in range(100):
            for index in range(3):
                seen.add(fuzz_mutations.guaranteed_malformed(
                    VALID_SOURCE, seed, index
                ).operator)
        self.assertGreaterEqual(len(seen), 4)

    def test_general_mutation_operators_change_source(self):
        self.assertGreaterEqual(len(fuzz_mutations.GENERAL_MUTATION_OPERATORS),
                                6)
        for operator in fuzz_mutations.GENERAL_MUTATION_OPERATORS:
            mutation = fuzz_mutations.apply_general_operator(
                VALID_SOURCE, operator, random.Random(7)
            )
            self.assertIsInstance(mutation, fuzz_mutations.Mutation)
            self.assertEqual(mutation.operator, operator)
            self.assertTrue(mutation.description)
            self.assertNotEqual(mutation.source, VALID_SOURCE)

    def test_general_mutation_determinism_and_coverage(self):
        first = fuzz_mutations.general_mutation(VALID_SOURCE, 99, 2, 1)
        second = fuzz_mutations.general_mutation(VALID_SOURCE, 99, 2, 1)
        self.assertEqual(first, second)

        chain_a = fuzz_mutations.general_mutations(VALID_SOURCE, 99, 2, 3)
        chain_b = fuzz_mutations.general_mutations(VALID_SOURCE, 99, 2, 3)
        self.assertEqual(len(chain_a), 3)
        self.assertEqual(chain_a, chain_b)
        for mutation in chain_a:
            self.assertIn(mutation.operator,
                          fuzz_mutations.GENERAL_MUTATION_OPERATORS)
            self.assertIsInstance(mutation.source, str)

        seen = set()
        for seed in range(120):
            for mutation in fuzz_mutations.general_mutations(
                VALID_SOURCE, seed, 0, 3
            ):
                seen.add(mutation.operator)
        self.assertEqual(seen, set(fuzz_mutations.GENERAL_MUTATION_OPERATORS))


if __name__ == "__main__":
    unittest.main()
