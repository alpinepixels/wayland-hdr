Kodi Playback Architecture Engineering Charter
Purpose

The purpose of this project is not simply to add features or fix bugs.

Its purpose is to transform Kodi's playback pipeline into a deterministic, explicit, and verifiable architecture where ownership, state, and resource lifetime are clearly defined and unambiguous.

Every change made to this project must move the architecture toward greater correctness, determinism, maintainability, and observability.

Bug fixes are considered successful only when they eliminate the architectural cause of the problem rather than masking its symptoms.

Vision

Kodi's playback engine has evolved over many years through incremental improvements. While functional, many critical systems rely on implicit ownership, hidden state, and historical assumptions that make reasoning about behaviour increasingly difficult.

This project seeks to replace those assumptions with explicit engineering models.

The long-term objective is a playback engine in which every resource has a clearly defined lifetime, every state transition is intentional, and every subsystem behaves predictably under normal operation, recovery, seeking, pausing, reconfiguration, and shutdown.

The resulting architecture should be understandable not only by its original author, but by any competent engineer joining the project years later.

Core Principles
1. Fix Causes, Never Symptoms

Software defects are rarely isolated failures.

Most originate from ambiguity within the architecture.

When a bug is discovered, the objective is to identify and remove the underlying architectural weakness.

Temporary workarounds, exception handling, and special cases must never become permanent substitutes for correct design.

2. Every Resource Has One Authoritative Owner

Every resource within the playback pipeline has exactly one authoritative owner at every point in its lifetime.

This applies equally to:

decoded video frames
render slots
presentation records
GPU resources
audio packets
decoder surfaces
clocks
synchronisation objects
backend resources

Ownership must never be inferred from container membership, pointer location, boolean flags, or execution order.

Ownership must be represented explicitly by the architecture itself.

3. State Must Be Explicit

Implicit state is one of the largest sources of architectural complexity.

State should be represented using well-defined state machines and meaningful enumerations rather than combinations of loosely related boolean variables.

An engineer should be able to determine the complete state of a subsystem by inspecting its explicit model rather than reconstructing hidden assumptions from scattered code.

Invalid states should be impossible wherever practical and immediately detectable where they cannot be eliminated.

4. Lifetimes Are Deterministic

Every object progresses through a clearly defined lifecycle.

Each resource must have:

a well-defined creation point
explicit ownership transitions
clearly documented responsibilities
one authoritative retirement
no possibility of accidental resurrection

Resource lifetimes should be explainable without reference to implementation details.

5. Identity Is Immutable

Identity represents provenance.

Once assigned, it never changes.

Ownership may change.

Location may change.

Representation may change.

Identity must not.

Frame generations, packet identities, epochs, sequence numbers, and similar identifiers exist to guarantee deterministic reasoning throughout the pipeline.

6. Validation Is Part of the Architecture

Validation is not debugging.

Assertions, ownership verification, invariant checking, generation validation, and transition verification are architectural components.

Their purpose is to detect violations immediately rather than allowing corruption to propagate deeper into the system.

Every important architectural assumption should be capable of being verified.

7. Architecture Before Optimisation

Performance improvements are valuable only after correctness has been established.

The order of priorities is:

Correctness
Determinism
Maintainability
Observability
Performance

Optimisation must never reduce architectural clarity or weaken ownership guarantees.

8. Build Systems That Explain Themselves

The architecture should be discoverable from the code itself.

Subsystems should communicate their intent through structure rather than comments.

If extensive explanation is required to understand ownership or behaviour, the design should be reconsidered.

The best architecture is one that naturally teaches itself.

9. Remove Ambiguity

Ambiguity accumulates technical debt.

Every architectural improvement should reduce uncertainty.

It is preferable to design systems where incorrect behaviour is impossible than to detect it after it occurs.

The simplest system is not the one with the fewest lines of code.

It is the one with the fewest possible interpretations.

10. Every Change Must Improve the Architecture

Every contribution should achieve at least one of the following:

reduce ambiguity
simplify ownership
reduce coupling
improve determinism
strengthen validation
improve documentation
eliminate obsolete behaviour
simplify reasoning

Changes that increase complexity without corresponding architectural benefit should be reconsidered.

11. Make the Invisible Visible

Complex systems become maintainable when their hidden behaviour becomes observable.

Wherever practical, important architectural concepts should be represented explicitly.

Examples include:

ownership records
frame generations
packet lineage
state machines
transition logging
lifecycle validation
diagnostic tracing

Making state visible allows engineers to reason about behaviour rather than infer it.

Observability is considered a core design feature rather than a debugging convenience.

Engineering Workflow

Every significant change follows the same disciplined process.

Understand the existing behaviour
        ↓
Identify ownership
        ↓
Define invariants
        ↓
Design the architectural change
        ↓
Implement incrementally
        ↓
Validate invariants
        ↓
Build
        ↓
Test
        ↓
Review
        ↓
Commit

Skipping stages generally increases technical debt and reduces confidence in the resulting implementation.

Definition of Done

A task is considered complete only when:

the implementation satisfies the documented architecture
ownership remains explicit
invariants are preserved
validation remains meaningful
diagnostics remain accurate
the project builds successfully
relevant tests pass
runtime behaviour has been verified where appropriate
documentation has been updated if architectural behaviour changed

Compilation alone does not constitute completion.

The Role of Artificial Intelligence

Artificial intelligence is an engineering assistant, not an architectural authority.

AI may assist with:

implementation
refactoring
analysis
testing
documentation
code review
repetitive engineering tasks

Architectural direction remains governed by this charter and the accompanying engineering documentation.

If an implementation conflicts with the architectural principles defined here, the implementation should be changed rather than the principles weakened.

Long-Term Goal

The ultimate objective is not simply a better version of Kodi.

The objective is a playback architecture whose behaviour is deterministic, whose ownership is explicit, whose state is understandable, and whose correctness can be reasoned about from first principles.

When complete, every engineer should be able to trace the lifetime of a video frame, an audio packet, a presentation, or a GPU resource from creation to retirement without ambiguity.

The architecture should explain itself.

The code should reflect the architecture.

The implementation should be the inevitable consequence of a sound design.
