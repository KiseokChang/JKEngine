# JKEngine Project Rules

## Safety

- MUST run the full compile and self-test gates after any bulk or mechanical edit, before committing.
- NEVER let a check, probe, or self-test skip silently when a required tool or file is missing; report absence as a failure.
- NEVER print hardcoded success counts or fixed literals; MUST derive reported values from measured output.
- MUST consume the complete stdout before parsing status or transcript rows, and MUST capture stderr separately.
- MUST poll for the target condition in UI or process races; NEVER rely on fixed sleeps.
- MUST retrieve required artifacts before any remote cleanup or deletion.

## C++ TU split

- MUST place `#include` directives at file scope, never inside a namespace.
- MUST promote anonymous-namespace helpers and remove `static` when a symbol crosses TU boundaries.
- MUST move one stage per commit and gate every stage on self-test PASS.
- MUST verify the permission-matrix invariants after hub extraction: row count, unique tool names, closed vocabulary.

## Text contract

- MUST define the text rendering contract (atlas and font fallback) before app-level fixes.
- MUST promote repeated per-app bugs to structural audits instead of patching each app.

## Packaging and deploy

- MUST verify md5 over a minimized subset; NEVER rely on full-archive transfer.
- NEVER assume `/tmp` exists on a remote device.
- MUST grep for IPv4 literals and require zero before release.

## Windows TTS

- MUST return immediately after a successful spawn; closing the process handle is not a kill.
- NEVER assert on spawned-process completion inside self-tests.

## Documentation

- MUST leave a docs settlement commit at the end of a long autonomous session.

<!-- ruflo-offline knowledge:begin -->
## Knowledge

- When the `ruflo-offline` skill is available, MUST use it before planning non-trivial work: run `ruflo-brief --project . --query "<task>" --include knowledge,patterns,guidance --top 5 --budget 1500 --prompt-only`, then apply only the relevant knowledge and guards.
- When the skill is available, MUST run `pattern-check --text "<symptom or task>"` before bulk or mechanical edits, and treat matches as candidates to verify against the current code.
- When memory is available, MUST store non-obvious fixes as worklog entries and promote reusable ones to knowledge; NEVER store secrets, tokens, or raw logs.
- If the skill or memory is unavailable, report that and continue; NEVER invent memory results. If nothing relevant exists, say "기록 없음".
<!-- ruflo-offline knowledge:end -->
