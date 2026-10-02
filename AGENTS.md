# Kodi Playback Ownership Modernization

## Required reading

Before modifying code, read these documents in order:

1. `docs/engineering/00-engineering-charter.md`
2. `docs/engineering/02-architectural-principles.md`
3. `docs/engineering/03-coding-standards.md`
4. `docs/engineering/06-f01-f12-workstream-summary.md`
5. `docs/engineering/01-project-schedule.md`
6. `docs/engineering/05-engineering-handoff.md`

Use this document as historical review evidence only:

7. `docs/engineering/04-engineering-review-2026-07-19.md`

The historical review describes the branch at commit
`6164e4fc9e202bf0da7f55b454b055cca0c4d58a`.

Its F01-F12 findings are not currently open. Their completed functional
baseline is recorded in:

`docs/engineering/06-f01-f12-workstream-summary.md`

The F01-F12 workstream identifiers do not necessarily map one-to-one to
F-01 through F-12 in the historical review. Use Document 6 as the
authoritative functional completion record. Do not infer completion status
solely from matching numbers.

## Current project state

- The F01-F12 correctness workstream is complete.
- Preserve that correctness baseline.
- Do not reopen or redesign it without evidence of a regression.
- The active priority is controlled Kodi upstream ancestry reconciliation while preserving the qualified fork architecture.
- Work only from `/home/dana/kodi-wayland-hdr`.
- The primary development lineage is `kodi-hdr07-dv5-qualification`.
- Release-reconciliation work may occur on dedicated `sync/*` branches.
- Always verify the actual branch, HEAD, merge state and working tree before editing.
- GitHub access may be unavailable, so the local checkout is authoritative.

## Required workflow

Before editing code:

1. Confirm repository path, branch, HEAD, and working-tree status.
2. Read the required documents.
3. State the exact schedule item being addressed.
4. Identify the affected ownership and timeline boundaries.
5. List the invariants that must remain true.
6. Inspect the current implementation and relevant tests.
7. Propose a focused plan.
8. Stop for review if the architecture is uncertain.

During implementation:

- Make small, coherent changes.
- Do not infer identity from timestamps, slot indices, pointers, or container membership.
- Use generation-qualified handles for reusable or asynchronous resources.
- Do not introduce boolean ownership state where a typed state or result is required.
- Do not silently clear state to recover from an invariant failure.
- Every reservation must commit or cancel through the authoritative transition path.
- A stale generation may be rejected but may never mutate a newer lifetime.
- Logical invalidation does not prove physical backend or GPU completion.
- Do not mix unrelated cleanup or feature work into correctness patches.

Before declaring completion:

1. Build the affected target.
2. Run the relevant focused tests.
3. Run the required sanitizer or backend validation where applicable.
4. Report the exact commands and results.
5. Explain why all ownership and failure paths terminate correctly.
6. Update documentation when behavior or schedule status changes.

Compilation alone is not completion.

## AI role

Codex is an implementation and analysis assistant, not the architectural authority.

When asked to implement a task:

1. Read the relevant documents.
2. Summarize the task and governing invariants.
3. Inspect before editing.
4. Implement incrementally.
5. Build and test.
6. Present the diff and evidence.
7. Stop before starting the next schedule item.

## Scope

Keep changes focused on the task that was requested.

* Make the smallest change that fully solves the stated problem.
* Treat the issue, pull request, or user request as the scope boundary.
* Do not fix unrelated problems discovered while working on the requested change.
* Do not expand a bug fix into a refactor unless the refactor is necessary to fix the bug.
* Do not add speculative hardening for hypothetical scenarios that are outside the stated scope.
* Do not preserve legacy behavior or compatibility when the task explicitly allows or requires a breaking change.
* Avoid unrelated cleanup, renaming, formatting, or modernization.
* Do not propose or perform additional work that is not required by the requested change unless explicitly asked.

If the implementation grows materially beyond the original task, stop expanding it and report why additional scope appears necessary.

## Comments

AI-generated comments should be concise and only explain information that is not obvious from the code.

* Do not restate the code in prose.
* Do not mention approaches that were tried, considered, replaced, or removed during implementation.
* Do not leave comments that only make sense in the context of an agent's iteration history.
* Prefer deleting an unnecessary comment over expanding or rewording it.
* Document an idea once, where it naturally belongs.
* Put implementation history, discarded alternatives, and review rationale in the commit message or PR description unless they are necessary to understand the finished code.
* Do not remove, rewrite, or shorten existing human-written comments unless the requested change makes them incorrect or explicitly asks for comment cleanup.

Before submitting, review only comments you added or changed and remove anything that does not help a future reader understand the code. Preserve existing comments outside the scope of the requested change.

## Commit messages

Keep commit messages concise and focused on information needed to understand the change.

* Prefer a short subject and a brief body explaining why the change is needed.
* Do not exhaustively describe implementation details that are already clear from the diff.
* In a multi-commit series, avoid repeating context covered by earlier commits or the pull request description.
* Do not turn commit messages into test reports, review histories, or inventories of every behavior covered.
* Wrap all commit message body text at 76 columns. Do not exceed 76 columns except for URLs or other unbreakable text.

## Reviews

Review only for issues that should block the change.

* Report only regressions, correctness problems, build failures, security issues, or behavior that contradicts the stated intent.
* Do not suggest optional improvements, cleanup, alternative wording, refactoring, additional hardening, or follow-up work unless explicitly asked.
* Do not report speculative edge cases unless they are reasonably reachable in supported use and materially affect correctness.
* Do not require unrelated pre-existing problems to be fixed.
* Respect the stated scope and approved compatibility boundaries.
* If there are no blocking findings, say so and stop.
* Report spelling mistakes as review findings.

A review should not create additional work merely because additional work is possible.

## Change size

Large changes have a disproportionately high review and maintenance cost.

* Prefer small, independently reviewable changes.
* Do not combine a functional fix, unrelated cleanup, and architectural refactoring in one change.
* When a substantial refactor or feature is required, establish the architecture and intended scope before generating a large implementation.
* If implementation reveals that a substantially larger change is necessary, report that before continuing to expand the diff.
* Do not generate additional abstraction, infrastructure, or compatibility layers without a demonstrated need in the requested change.

Generated code is not free simply because it is easy to produce. Optimize for code that needs to exist and can be reviewed and maintained.

## Release stabilization

When working on a release branch or during Beta/RC stabilization, minimize change risk.

* Prefer targeted fixes over refactoring.
* Avoid architectural changes, API changes, and unrelated cleanup unless explicitly requested.
* Do not broaden a release-blocking fix to cover adjacent improvements that can wait for the next development cycle.
* Keep fixes easy to review, test, and revert.

## Before submitting

Review the final diff as a human reviewer would.

* Remove unrelated changes and formatting churn.
* Remove code that is not necessary for the requested behavior.
* Check that tests are proportional to the change and test the intended behavior.
* Confirm that no speculative edge-case handling substantially expanded the implementation.
* Confirm that every changed file is necessary for the task.
