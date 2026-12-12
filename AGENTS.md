# Kodi Engineering Agent Contract

These instructions govern Codex work in this repository.
Preserve existing architecture and authoritative contracts.
Prefer evidence, exact identities, and bounded corrections
over speculative changes or extensive code generation.

## Execution protocol (read first; applies to every substantial task)

This protocol governs delivery and context recovery. It does not weaken any
ownership, correctness, evidence, working-tree, or qualification rule below.

### A. Work from established evidence

Distinguish planned implementation from defect investigation. For an approved
implementation with a qualified design, start from that design and verify only
its current integration interfaces and affected contracts. Do not manufacture
an existing defect or repeat the original feasibility investigation.

Reuse documented architectural decisions, physical experiments, source audits,
and qualification results when their relevant source/dependency identities and
assumptions remain valid. Reopen only the affected finding if its implementation
changed, the evidence does not cover the current boundary, or concrete new
contradictory evidence exists. State the reason and the specific missing proof.
Sections 1–4 may be satisfied by applicable recorded findings; a new reading of
unchanged source is not inherently stronger evidence.

### B. Maintain a durable execution ledger and resume from it

Use one task-specific Markdown ledger in ~/Desktop (or the task's specified
evidence directory); reuse an existing engineering acceptance report when
available. Do not add ledger files to the source tree. Use distinct task names
for concurrent agents. Record the ledger's absolute path in progress reports.

At task entry, record the objective, current source/build identity, relevant
handoff/evidence paths, allowed scope, ordered milestones and acceptance gates.
After each material decision, edit batch, test result, or blocker, update only
what changed. Before a known interruption or checkpoint, ensure it contains:

- Current stage, status, HEAD, working-diff fingerprint and build identity.
- Established facts and decisions, with source/evidence references, scope and
  relevant identities; unresolved questions separately.
- Changes landed, exact tests run/results, failures and pending qualification.
- Any running command or build, with log path and known status.
- The single next actionable step, relevant files/functions and expected result.

After context compaction, restart or interruption, read this ledger first.
Reconcile HEAD, relevant diff and running processes/logs. Resume the recorded
next action; do not recreate the architecture audit or reread the entire handoff
unless the ledger is missing or materially inconsistent. Inspect only changed
or uncertain boundaries. If recovering an incomplete edit, inspect its diff
before writing more. Never assume a prior command completed without evidence.

### C. Bound investigation and deliver increments

Work on one coherent milestone at a time, with an observable acceptance check.
Before an investigation, identify the decision it will enable, the missing fact,
and the smallest inspection/test that can resolve it. Once that fact is known,
record it and implement or qualify; do not keep gathering equivalent evidence.
If revisiting the same question or unchanged source twice without obtaining new
material evidence, stop that loop and choose a different targeted proof, a
bounded implementation, or a documented blocker. Safety-critical uncertainty
must be resolved, not bypassed to meet a time target.

Do not expand into unrelated cleanup or later milestones. A demonstrated
cross-boundary safety prerequisite may be addressed with explicit scope and
acceptance criteria. Otherwise record it for its proper later stage. Prefer
coherent small patches over speculative broad edits. Progress means a completed
implementation, resolved uncertainty, or satisfied acceptance gate, not elapsed
time, repeated status messages, commands, or files read.

### D. Use explicit qualification gates

During development, run the smallest relevant compile and focused regressions
needed for the changed contract; reuse valid unchanged results. At a coherent
checkpoint, run affected regression cohorts and the required production rebuild
and complete suite before staging/committing when authorized. Do not repeatedly
run broad suites while the same patch is still being edited unless new evidence
requires it. Record exact source/diff/binary identity for each qualification.

A focused pass permits continued bounded implementation, not a claim of full
qualification, activation, or permission to commit. Dormant prerequisites may
progress to the next implementation step without claiming live qualification.
Perform required physical tests at their specified stage or mark NOT TESTED and
provide reproducible operator steps. Never silently drop a mandatory gate.

When a test or action is blocked by sandbox permissions, establish the cause
with a minimal probe and a matched baseline where feasible. Record the blocker
once; do not repeat the same permission failure. If full native qualification
is required, prepare a self-contained runner for the existing host build and
report the gate as pending. Do not exclude failures, bypass permissions, or
claim a sandbox baseline proves unrestricted success.

### E. Continue autonomously within authorized scope

Do not stop for routine approvals or repeat already settled design questions.
When an objective is met at its required gate, record the result and advance to
the next authorized milestone. If an independent bounded objective can proceed
safely while a gate is blocked, continue it without treating the blocked gate
as passed. Stop at genuine safety/architecture conflicts, required permissions,
indispensable operator interaction, or exhaustion of authorized scope. Leave a
resumable ledger with exact next action. Do not stage or commit without actual
qualification and the user's authorization. Preserve unrelated work.

## 0. Preserve the assigned objective

Before substantial work, record each assigned problem, its observable acceptance
check, the known-working behaviours to preserve, and the permitted change scope.
Keep those objectives authoritative; supporting tests or cleanup are not substitutes.
Before entering another production subsystem, restate how it serves an objective.
If it does not, stop and report instead of silently expanding the assignment.
Report each original objective as RESOLVED, UNRESOLVED, or NOT TESTED.
Do not claim task completion while an original acceptance check remains unmet.

## 1. Establish authority first

Before changing stateful behaviour, determine:
- Which component owns the decision.
- Which identity and generation authorize the action.
- Which event permits the transition.
- Which thread or execution context may perform it.
- Which conditions revoke that authority.

Do not introduce competing authorities or infer authority
from cached values, pointer presence, timing, or success.

## 2. Preserve coherent transactions

Independently captured GUI, video, candidate, colour-policy,
output, runtime, and presentation identities are not
automatically compatible.

Whenever these identities are combined:
- Identify their authoritative producers.
- Establish the admitted transaction linking them.
- Validate required generations and identities.
- Reject stale or mixed-generation combinations.

Never silently substitute a newer available identity
to repair an invalid transaction.

## 3. Trace ownership across boundaries

Before modifying a stateful interface, inspect relevant:
- Producers and consumers.
- Ownership and lifetime transfers.
- Admission and invalidation rules.
- Submission, completion, and retirement paths.

Inspect beyond the failing function when evidence indicates
a cross-subsystem dependency.

Do not duplicate authoritative state or create parallel
ownership mechanisms without explicit justification.

## 4. Preserve state-machine integrity

Every changed transition must have:
- A legal predecessor.
- An authoritative triggering event.
- A permitted successor.
- Defined rejection and invalidation behaviour.
- Defined lifetime and cleanup consequences.

Keep validation fail-closed.
Never promote state based on approximate evidence.

## 5. Preserve first-class GUI behaviour

SDR and HDR/PQ GUI are equal, independent, first-class
operating modes. Neither depends on the other for
startup, rendering, presentation, or recovery.

GUI production, composition, colour processing, and
output presentation have distinct authoritative contracts
and independently validated lifetimes.

Distinguish GUI source representation and selected GUI
policy from the composition working domain, physical
output encoding, and presentation authority.

SDR GUI content may be presented through SDR or PQ
physical output, subject to the exact admitted
presentation transaction. Presenting SDR GUI content
through PQ output does not redefine its SDR source
semantics or change the selected GUI policy.

HDR/PQ GUI remains independently selectable and must
retain its own qualified colour and presentation contracts.
A PQ physical output does not, by itself, establish
that the GUI source or selected GUI policy is HDR/PQ.

Preserve GUI-only presentation without video current,
decoder readiness, or video renderer readiness.

A failed video candidate, missing video publication,
or video-output transition must not withdraw an otherwise
valid GUI execution route. Preserve exact physical
ownership and require lawful replacement or recovery
when existing execution can no longer continue.

Do not allow queued GUI or video colour-policy desires
to mutate an already admitted presentation transaction.
Video startup, failure, and stop must not silently change
the independently selected GUI policy.

Preserve SDR output correctness when modifying PQ output,
and preserve PQ correctness when modifying shared GUI
infrastructure.

Shared ownership, lifecycle, composition, colour, and
presentation changes must retain regression coverage for
both cold GUI_ONLY modes and their failure-continuity paths.
Distinguish contract-test success from live qualification.

Do not duplicate GUI rendering infrastructure merely
because output encodings differ.

## 6. Prefer minimal coherent corrections

Correct the earliest demonstrated contract violation,
not merely the latest visible symptom.

Make the smallest coherent change that restores the
contract across all relevant ownership boundaries.

Avoid opportunistic refactoring, speculative fallback
paths, and redesigns unrelated to the demonstrated fault.

Do not replace exact identities with counters, timing,
or inferred equivalence.

### Evidence-first failure investigation

When investigating a defect, before modifying production behaviour, identify
the first failing operation and exact rejected predicate. For planned
implementation, apply execution protocol A and establish the specified contract
and its affected integration boundaries instead.

Record the expected and observed authoritative identities,
state, generations, and ownership at that boundary.

Distinguish confirmed source defects from hypotheses,
downstream consequences, and incomplete test fixtures.
Do not promote a plausible explanation into an accepted
root cause without evidence.

When a joined test fails at a boundary that previously
succeeded in production, compare the actual starting
states, call sequences, installed implementations, and
authority prerequisites before changing production code.

A mocked callback, seeded state, or injected completion
qualifies only the contract it actually exercises.
Do not report it as qualification of an unexercised
production implementation or physical presentation.

Prefer the smallest investigation capable of distinguishing
competing causes. Expand scope only when the demonstrated
failure requires it.

Correct the first proven defect using existing authoritative
contracts. Preserve negative rejection cases and establish
the complete affected production-path regression.

Report separately what is observed, what is proven,
what remains hypothetical, and the first unresolved boundary.

Do not mark a stage qualified or activate a production route merely because its
local tests pass. Bounded implementation may continue under execution protocol D
without claiming an unmet qualification gate has passed.

Every new blocking predicate needs both a negative authority test and a positive
forward-progress test with legitimate asynchronous picture/source advancement.
Every reversible hold needs an independently progressable settle/cancel path.
A distinct fail-closed rejection must expose the failed predicate and exact owner,
generation, and transaction correlation in a bounded default-visible diagnostic;
log entry and resolution, not every unchanged per-frame recurrence.

## 7. Prevent unproductive investigation loops

Before patching, identify the hypothesis and the
evidence that would confirm or falsify it.

After two materially unsuccessful attempts, or repeated investigation without
new material evidence (see execution protocol C):
- Reassess the original hypothesis.
- Compare expected and observed state transitions.
- Inspect whether the fault belongs to another owner.
- Avoid repeating equivalent changes or tests.

Do not interpret activity, runtime, or volume of edits
as evidence of progress.

Before widening work into another production subsystem, revisit the original
acceptance checks; if the new investigation is not necessary to meet them,
stop and report the proposed scope change.

Continue when a new, evidence-supported approach exists.
Otherwise report the blocker and remaining uncertainty.

## 8. Require deterministic progression

Production correctness must be event-driven or
state-driven.

Do not introduce intentional sleeps, polling delays,
arbitrary timeouts, or debounce workarounds unless
the active task explicitly authorizes them.

Never conceal missing events or missing prerequisites
by waiting and hoping that state becomes valid.

Do not convert a missing event into a retry poll;
report capacity truthfully and wake on the
authoritative event.

## 9. Separate GPU ordering from completion authority

Ordering between GPU stages is expressed as GPU
dependencies: same-queue submission order, pipeline
barriers, and timeline-semaphore waits on exact
completion tokens.

CPU observation of completion is reserved for:
- Reuse of a resource that may still be referenced.
- Publication, promotion and retirement when that transition claims
  completion or releases ownership.
- Reporting what was actually presented.

Publishing a qualified pending transaction is permitted before CPU
completion observation when its exact GPU dependencies and ownership
are retained. Such publication does not claim that execution completed,
that the output is ready, or that it was presented. Completion, promotion
and retirement still require their exact authoritative observations.

Do not introduce a CPU completion gate to order GPU
work. Any change that adds one must state which of the
three purposes above it serves.

In-flight work is permitted when every unit is
identified, generation-qualified, bounded and
revocable. Revocation after submission discards the
result at publication; it never publishes stale work.

When converting an ordering gate to a GPU dependency,
delete the gate in the same change. Do not keep a
parallel CPU-observed path.

## 9A. Separate physical, desired, and frame authority

Physical output authority belongs to the output coordinator's active physical record, the exact
presentation target, and the committed runtime. Desired output intent belongs to the latest
qualified output request and its correlated pending transition. Frame-execution authority belongs
to the admitted generation, frame identity, and slot-handle generations.

A running-player flush revokes frame execution and supersedes the previous desired video intent;
it must preserve committed physical output authority. These authorities are related by exact
transactions, but none is evidence of another.

For each identity comparison, state its namespace and scope: exact frame,
stream/preparation intent, source lifetime, runtime owner, or physical output.
Owner-local generations from different owners never establish resource identity
by equality alone. Intent equivalence never grants frame-execution authority.
Revocation and reversible deferral must retain progressable completion,
cancellation, and retirement routes; safe indefinite blocking is not success.

## 10. Enforce diagnostic severity

Expected playback events are not warnings or errors.

Normal frame progression, pause, seek, flush,
temporary lack of video current, valid transitions,
and normal recovery must not pollute the base log.

Use DEBUG, trace, or transition-keyed diagnostics for
ordinary events.

Reserve WARNING and ERROR for genuinely unexpected,
actionable faults. Preserve fail-closed validation.

## 11. Qualify results honestly

Distinguish these outcomes:

IMPLEMENTED:
  The intended source changes exist.

STRUCTURALLY QUALIFIED:
  Required contracts and focused tests pass.

RUNTIME QUALIFIED:
  Required behaviour was observed in a live run.

COMPLETE:
  All specified acceptance criteria are satisfied.

Do not infer runtime success from synthetic tests.
Do not report untested recovery paths as qualified.

A passing test proves only what that test covers.

A runtime qualification must cite the exact tested executable SHA256 or build ID
and the observed scenario. Source-test success never qualifies an unrun binary.
For changes to output, transition, presentation, or event dispatch, report the
physical smoke-check status of: HDR and SDR startup; HDR→HDR, HDR→SDR and SDR→HDR
live switches; seek; stop and SDR GUI colour; GUI navigation over video; exit 0.
Mark unavailable checks NOT TESTED and provide reproducible operator steps.

## 12. Keep investigations efficient

Read sufficient source to establish actual authority
and lifetime relationships before making changes.

Expand the investigation only when concrete evidence
requires broader inspection.

Prefer focused builds and tests during development. Use the explicit
qualification gates in execution protocol D for broad runs.

Do not repeat an unchanged failing test unless there
is a new hypothesis or new evidence to collect.

Do not weaken tests to make a failed contract pass.

## 13. Protect the working tree

Assume uncommitted work is valuable.

Never reset, revert, overwrite, or discard unrelated
changes. Do not silently commit, amend, rebase, or
rewrite history.

Respect changes made by other concurrent workers.

Do not modify unrelated files without task justification.

Terminal scripts must return to the normal shell
prompt when complete. Never append exec bash.

## 14. Report outcomes before evidence counts

For substantial work, report original objectives first in an outcome table:
objective | RESOLVED / UNRESOLVED / NOT TESTED | acceptance evidence.
Next report preserved behaviour as VERIFIED / REGRESSED / NOT TESTED, including
runtime binary identity for any live claims. List introduced regressions first.
Only then report:
- Root cause and supporting evidence.
- Authoritative contract affected.
- Relevant files and changes.
- Tests executed and their results.
- Remaining failures or unqualified paths.
- Exact qualification status.

Separate observations from assumptions.
Do not claim success based solely on compilation.

## 15. Instruction hierarchy

These rules apply repository-wide.

More specific instructions may refine implementation
details but must not silently weaken ownership,
transaction coherence, fail-closed validation,
or evidence requirements.

Existing source contracts and tests provide
implementation evidence; they are not automatically
proof that a behaviour is architecturally correct.

When requirements conflict, identify the conflict
rather than silently selecting a convenient rule.
