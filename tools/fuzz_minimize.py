#!/usr/bin/env python3
"""Bounded deterministic delta-debugging minimizer for fuzz inputs."""

from dataclasses import dataclass
import time
from typing import Callable, List, Tuple

import fuzz_mutations


@dataclass(frozen=True)
class MinimizeResult:
    source: str
    evaluations: int
    elapsed: float
    improved: bool
    budget_exhausted: bool


class _Evaluator:
    def __init__(self, predicate: Callable[[str], bool], max_evaluations: int,
                 time_budget: float):
        self.predicate = predicate
        self.max_evaluations = max_evaluations
        self.time_budget = time_budget
        self.start = time.monotonic()
        self.evaluations = 0
        self.exhausted = max_evaluations <= 0 or time_budget <= 0.0

    def elapsed(self) -> float:
        return time.monotonic() - self.start

    def has_budget(self) -> bool:
        if self.exhausted:
            return False
        if self.evaluations >= self.max_evaluations:
            self.exhausted = True
            return False
        if self.elapsed() >= self.time_budget:
            self.exhausted = True
            return False
        return True

    def __call__(self, candidate: str):
        if not self.has_budget():
            return None
        self.evaluations += 1
        result = bool(self.predicate(candidate))
        if self.evaluations >= self.max_evaluations:
            self.exhausted = True
        return result


def _delta_reduce(units: List[Tuple[str, bool]], evaluator: _Evaluator) -> List[Tuple[str, bool]]:
    """Greedily remove contiguous chunks of removable units while true."""
    positions = [i for i, (_, removable) in enumerate(units) if removable]
    if not positions:
        return units
    chunk = max(1, len(positions) // 2)
    while chunk >= 1:
        index = 0
        while True:
            positions = [i for i, (_, removable) in enumerate(units) if removable]
            if index >= len(positions):
                break
            if not evaluator.has_budget():
                return units
            end = min(index + chunk, len(positions))
            removed = set(positions[index:end])
            candidate_units = [
                unit for position, unit in enumerate(units)
                if position not in removed
            ]
            candidate = "".join(text for text, _ in candidate_units)
            current = "".join(text for text, _ in units)
            if candidate == current:
                index = end
                continue
            outcome = evaluator(candidate)
            if outcome is True:
                units = candidate_units
                # Keep index at the same position; following units shifted left.
            else:
                index = end
        chunk //= 2
    return units


def minimize_source(source: str, predicate: Callable[[str], bool], *,
                    time_budget: float = 5.0,
                    max_evaluations: int = 200) -> MinimizeResult:
    """Shrink source while preserving predicate; never modifies the input."""
    original = source
    evaluator = _Evaluator(predicate, max_evaluations, time_budget)
    if not evaluator.has_budget():
        return MinimizeResult(
            source=original,
            evaluations=evaluator.evaluations,
            elapsed=evaluator.elapsed(),
            improved=False,
            budget_exhausted=True,
        )

    if evaluator(original) is not True:
        return MinimizeResult(
            source=original,
            evaluations=evaluator.evaluations,
            elapsed=evaluator.elapsed(),
            improved=False,
            budget_exhausted=evaluator.exhausted,
        )

    # Stage 1: line/chunk removal.
    lines = [(line, True) for line in original.splitlines(keepends=True)]
    lines = _delta_reduce(lines, evaluator)
    current = "".join(text for text, _ in lines)
    if not lines:
        current = ""

    # Stage 2: token deletion over non-whitespace tokens.
    if evaluator.has_budget():
        tokens = []
        for token in fuzz_mutations.tokenize_c(current):
            removable = token.kind != "whitespace"
            tokens.append((token.text, removable))
        tokens = _delta_reduce(tokens, evaluator)
        current = "".join(text for text, _ in tokens)

    # Stage 3: character deletion over non-whitespace characters.
    if evaluator.has_budget():
        characters = [(ch, not ch.isspace()) for ch in current]
        characters = _delta_reduce(characters, evaluator)
        current = "".join(text for text, _ in characters)

    return MinimizeResult(
        source=current,
        evaluations=evaluator.evaluations,
        elapsed=evaluator.elapsed(),
        improved=current != original,
        budget_exhausted=evaluator.exhausted,
    )
