# Product Guidelines

## Voice and Tone

Professional and technical: precise, spec-oriented wording; no fluff; assumes
C and compiler knowledge.

## Design Principles

- Correctness and verifiability over speed.
- Minimal diffs and no drive-by churn.
- No hidden state or faked behavior.
- Readable, well-commented code and good diagnostics for users of the
  compiler.

## Documentation Standards

- State what is implemented and what is a stub; never describe unimplemented
  behavior as working.
- Cite concrete locations (file, function, command) for consequential claims.
- Reference the C standard (ISO/IEC 9899, `docs/n1256.pdf`) for language
  semantics rather than paraphrasing it.
