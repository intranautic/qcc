"""Deterministic token/source mutations for the qcc fuzzer.

This module deliberately separates guaranteed-malformed operators (whose
result must be rejected by a C parser) from general mutations (whose result is
allowed to be valid or invalid and must only be handled gracefully).
"""

from dataclasses import dataclass
import hashlib
import random
import re


@dataclass(frozen=True)
class Token:
    text: str
    start: int
    end: int
    kind: str


@dataclass(frozen=True)
class Mutation:
    source: str
    operator: str
    description: str


GUARANTEED_MALFORMED_OPERATORS = (
    "remove-final-brace",
    "stray-at",
    "unterminated-char",
    "unterminated-string",
    "missing-main-paren",
    "insert-top-level-garbage",
    "append-unclosed-brace",
    "append-extra-brace",
)

GENERAL_MUTATION_OPERATORS = (
    "delete-token",
    "duplicate-token",
    "replace-token",
    "perturb-literal",
    "perturb-operator",
    "manipulate-delimiter",
    "truncate-source",
    "insert-token",
)

_NUMBER_RE = re.compile(
    r"(?:"
    r"0[xX][0-9a-fA-F]+"
    r"|(?:[0-9]+\.[0-9]*|\.[0-9]+|[0-9]+)(?:[eE][+-]?[0-9]+)?"
    r")[uUlLfF]*"
)

_IDENT_RE = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")

_PUNCTUATORS = (
    ">>=", "<<=", "...",
    "->", "++", "--", "<<", ">>", "<=", ">=", "==", "!=",
    "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "&&", "||",
)

_OPERATORS = (
    "+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>", "==", "!=",
    "<", "<=", ">", ">=", "&&", "||", "=", "+=", "-=", "*=", "/=",
    "%=", "&=", "|=", "^=", "<<=", ">>=", "++", "--",
)

_DELIMITERS = (";", ",", "(", ")", "{", "}", "[", "]")


def tokenize_c(source):
    """Tokenize C source while preserving an exact lossless round trip."""
    tokens = []
    i = 0
    n = len(source)
    while i < n:
        c = source[i]
        if c.isspace():
            start = i
            i += 1
            while i < n and source[i].isspace():
                i += 1
            tokens.append(Token(source[start:i], start, i, "whitespace"))
            continue
        if source.startswith("//", i):
            start = i
            i += 2
            while i < n and source[i] not in "\r\n":
                i += 1
            tokens.append(Token(source[start:i], start, i, "comment"))
            continue
        if source.startswith("/*", i):
            start = i
            end = source.find("*/", i + 2)
            i = n if end < 0 else end + 2
            tokens.append(Token(source[start:i], start, i, "comment"))
            continue
        if c == '"' or c == "'":
            quote = c
            start = i
            i += 1
            while i < n:
                if source[i] == "\\":
                    i += 2
                    continue
                if source[i] == quote:
                    i += 1
                    break
                i += 1
            kind = "string" if quote == '"' else "char"
            tokens.append(Token(source[start:i], start, i, kind))
            continue
        if c.isdigit() or (c == "." and i + 1 < n and source[i + 1].isdigit()):
            match = _NUMBER_RE.match(source, i)
            if match:
                tokens.append(Token(match.group(0), i, match.end(), "number"))
                i = match.end()
                continue
        if c.isalpha() or c == "_":
            match = _IDENT_RE.match(source, i)
            if match:
                tokens.append(Token(match.group(0), i, match.end(), "identifier"))
                i = match.end()
                continue
        matched = None
        for punct in _PUNCTUATORS:
            if source.startswith(punct, i):
                matched = punct
                break
        if matched is None:
            matched = c
        tokens.append(Token(matched, i, i + len(matched), "punctuator"))
        i += len(matched)
    return tokens


def content_hash(data):
    if isinstance(data, str):
        data = data.encode("utf-8")
    return hashlib.sha256(data).hexdigest()


def _stable_int(*parts):
    digest = hashlib.sha256()
    for part in parts:
        digest.update(str(part).encode("utf-8"))
        digest.update(b"\0")
    return int.from_bytes(digest.digest()[:8], "big")


def _replace_span(source, token, replacement):
    return source[:token.start] + replacement + source[token.end:]


def _require_operator(operator, operators):
    if operator not in operators:
        raise ValueError("unknown mutation operator: %s" % operator)


def apply_malformed_operator(source, operator):
    _require_operator(operator, GUARANTEED_MALFORMED_OPERATORS)
    if operator == "remove-final-brace":
        idx = source.rfind("}")
        if idx < 0:
            mutated = source + "\n}"
        else:
            mutated = source[:idx] + source[idx + 1:]
        description = "remove the final closing brace"
    elif operator == "stray-at":
        mutated = source + "\n@\n"
        description = "append an invalid @ token"
    elif operator == "unterminated-char":
        mutated = source + "\nchar fuzz_bad_char = 'x;\n"
        description = "append an unterminated character literal"
    elif operator == "unterminated-string":
        mutated = source + '\nchar fuzz_bad_string[] = "unterminated;\n'
        description = "append an unterminated string literal"
    elif operator == "missing-main-paren":
        idx = source.find("int main(void)")
        if idx < 0:
            idx = source.find("main(")
        if idx < 0:
            mutated = source + "\nint main(void {\n}\n"
        else:
            mutated = (source[:idx] + source[idx:].replace("(", "", 1))
        description = "remove the opening parenthesis from main"
    elif operator == "insert-top-level-garbage":
        mutated = "int = ;\n" + source
        description = "insert malformed top-level declaration"
    elif operator == "append-unclosed-brace":
        mutated = source + "\nvoid fuzz_unclosed(void) {\n"
        description = "append a function with an unclosed brace"
    elif operator == "append-extra-brace":
        mutated = source + "\n}\n"
        description = "append an extra closing brace"
    else:  # pragma: no cover - guarded above
        raise AssertionError(operator)
    return Mutation(mutated, operator, description)


def guaranteed_malformed(source, seed, index):
    rng = random.Random(_stable_int("malformed", seed, index,
                                    content_hash(source)))
    operator = rng.choice(GUARANTEED_MALFORMED_OPERATORS)
    return apply_malformed_operator(source, operator)


def _tokens_for_tokens(source):
    return [tok for tok in tokenize_c(source)
            if tok.kind not in ("whitespace", "comment")]


def _changed_or_append(source, candidate, suffix=";"):
    if candidate != source:
        return candidate
    return candidate + suffix


def _apply_general(source, operator, rng):
    tokens = _tokens_for_tokens(source)
    if not tokens:
        return Mutation(source + ";", operator, "append semicolon to empty source")

    if operator == "delete-token":
        tok = rng.choice(tokens)
        mutated = source[:tok.start] + source[tok.end:]
        return Mutation(_changed_or_append(source, mutated), operator,
                        "delete token %r" % tok.text)

    if operator == "duplicate-token":
        tok = rng.choice(tokens)
        mutated = _replace_span(source, tok, tok.text + tok.text)
        return Mutation(_changed_or_append(source, mutated), operator,
                        "duplicate token %r" % tok.text)

    if operator == "replace-token":
        tok = rng.choice(tokens)
        choices = [t.text for t in tokens if t.text != tok.text]
        choices.extend(["0", "1", "int", "x", "+", ";"])
        replacement = rng.choice(choices)
        mutated = _replace_span(source, tok, replacement)
        return Mutation(_changed_or_append(source, mutated), operator,
                        "replace token %r with %r" % (tok.text, replacement))

    if operator == "perturb-literal":
        literals = [tok for tok in tokens
                    if tok.kind in ("number", "string", "char")]
        if not literals:
            mutated = source + " 0"
            return Mutation(mutated, operator, "insert numeric literal")
        tok = rng.choice(literals)
        if tok.kind == "number":
            match = re.match(r"^(.*?)([uUlLfF]*)$", tok.text)
            core = match.group(1) if match else tok.text
            suffix = match.group(2) if match else ""
            if core and core[-1].isdigit():
                core = core[:-1] + str((int(core[-1]) + 1) % 10)
            else:
                core += "0"
            replacement = core + suffix
        elif tok.kind == "string":
            if len(tok.text) >= 2 and tok.text.endswith('"'):
                replacement = tok.text[:-1] + "x" + '"'
            else:
                replacement = '"fuzz"'
        else:
            replacement = "'y'" if tok.text != "'y'" else "'z'"
        mutated = _replace_span(source, tok, replacement)
        return Mutation(_changed_or_append(source, mutated), operator,
                        "perturb literal %r to %r" % (tok.text, replacement))

    if operator == "perturb-operator":
        operators = [tok for tok in tokens
                     if tok.kind == "punctuator" and tok.text in _OPERATORS]
        if not operators:
            mutated = source + " + "
            return Mutation(mutated, operator, "insert + operator")
        tok = rng.choice(operators)
        choices = [op for op in _OPERATORS if op != tok.text]
        replacement = rng.choice(choices)
        mutated = _replace_span(source, tok, replacement)
        return Mutation(_changed_or_append(source, mutated), operator,
                        "replace operator %r with %r" % (tok.text, replacement))

    if operator == "manipulate-delimiter":
        delimiters = [tok for tok in tokens
                      if tok.kind == "punctuator" and tok.text in _DELIMITERS]
        if not delimiters:
            mutated = source + ";"
            return Mutation(mutated, operator, "insert delimiter ;")
        tok = rng.choice(delimiters)
        action = rng.choice(("delete", "duplicate", "replace", "insert"))
        if action == "delete":
            mutated = source[:tok.start] + source[tok.end:]
            description = "delete delimiter %r" % tok.text
        elif action == "duplicate":
            mutated = _replace_span(source, tok, tok.text + tok.text)
            description = "duplicate delimiter %r" % tok.text
        elif action == "replace":
            choices = [d for d in _DELIMITERS if d != tok.text]
            replacement = rng.choice(choices)
            mutated = _replace_span(source, tok, replacement)
            description = "replace delimiter %r with %r" % (tok.text, replacement)
        else:
            replacement = rng.choice((";", ",", "{", "("))
            mutated = source[:tok.start] + replacement + source[tok.start:]
            description = "insert delimiter %r before %r" % (replacement, tok.text)
        return Mutation(_changed_or_append(source, mutated), operator, description)

    if operator == "truncate-source":
        if len(tokens) > 1:
            cut_tok = tokens[rng.randrange(1, len(tokens))]
            mutated = source[:cut_tok.start]
        else:
            mutated = source[:max(1, len(source) // 2)]
        return Mutation(_changed_or_append(source, mutated, ""), operator,
                        "truncate source at token boundary")

    if operator == "insert-token":
        insert_at = rng.choice([0, len(source)] +
                               [tok.start for tok in tokens] +
                               [tok.end for tok in tokens])
        insert = rng.choice([";", ",", "=", "(", ")", "{", "}", "x", "0",
                             "int", "+"])
        mutated = source[:insert_at] + insert + source[insert_at:]
        return Mutation(_changed_or_append(source, mutated), operator,
                        "insert token %r" % insert)

    raise AssertionError(operator)


def apply_general_operator(source, operator, rng):
    _require_operator(operator, GENERAL_MUTATION_OPERATORS)
    return _apply_general(source, operator, rng)


def general_mutation(source, seed, index, ordinal=0):
    rng = random.Random(_stable_int("general", seed, index,
                                    content_hash(source), ordinal))
    operator = rng.choice(GENERAL_MUTATION_OPERATORS)
    return apply_general_operator(source, operator, rng)


def general_mutations(source, seed, index, count):
    mutations = []
    current = source
    for ordinal in range(count):
        mutation = general_mutation(current, seed, index, ordinal)
        mutations.append(mutation)
        current = mutation.source
    return mutations
