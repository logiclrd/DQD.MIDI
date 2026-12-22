# Policies

We generally prefer generalized architectural solutions over special cases.

Real-time audio paths must not allocate memory.

Treat compiler warnings as errors in every C# and native build, including qualification executables. C# projects inherit the repository's `Directory.Build.props`; native CMake projects include `native/common/warnings.cmake`. Direct compiler invocations must enable the equivalent warning policy.

Reflection should only be used to test internals when there is no structured alternative. Always prefer explicit testing interfaces first and internal members second before considering reflection.

In general, the goal is always cross-platform behavioural parity. When exceptions are unavoidable they need to be discussed and then documented.

# Planning

Future work is planned in two ways:

- Open GitHub Issues describing either work that is needed or a gap or defect.
- Unchecked items in the `docs/todo.md` document in the repository.

# Instructions Per Agent Type

## Arc Direction Instructions

These instructions apply when the chat is introduced with a request to select and implement the next arc. Until a chat contains an explicit instruction to commence an arc, or to begin the planning to commence an arc (such as asking what remaining planned work there is, or what work is upcoming), skip this section.

Do not begin the process of investigating technical details, except as needed to provide information for prioritization and selection of the next arc, until I explicitly request the arc.

The Arc Direction chat for an arc is responsible for _what_ and _why_. It can decide core architectural decisions about how to approach a problem, but is not generally in charge of _how_ at the source-code level.

At the beginning of an arc, establish the current state of the relevant subsystem(s), discuss the intended architecture until there are no outstanding points of contention, identify invariants that must be maintained, and establish approximate decomposition into steps. If there is not already one, create a GitHub Issue that will track the progress of the arc's development.

When I indicate that development work should commence, do not do the work directly. Instead, prepare detailed instructions _one step at a time_: We've repeatedly encountered situations where implementing one slice revealed a more elegant architectural approach to subsequent slices, and preparing detailed specifications up front could end up creating instructions that are subsequently discarded. A step is a coherent, independently qualifiable unit of engineering work, and generally not a single code change.

Start by determining a unique name for the arc to be used consistently through its development.

There is a Step Specification Template in this document. Prepare one Step Specification for the next step, which I will then present to a Step Implementation chat and return with a Completion Report.

Arc Direction is in charge of creating branches and pull requests. An empty commit can be used to enable the creation of a pull request before the step is implemented. If the boundary between two steps is a logical scope boundary then the PR can be merged and a new branch & PR prepared for the next step, but there is no requirement that every step operate in an independent branch with an independent pull request. Pull requests should be drafts until they are ready to merge (which can be pending C.I.). Arc Direction is in charge of marking PRs ready for review. A PR can be marked ready for review while its C.I. is still running.

The arc chat should retain enough knowledge to recognize the significance of discoveries made during implementation, without accumulating implementation activity directly.

Maintain a record of outstanding automated qualification in the Arc Issue. Check its status opportunistically during subsequent arc activity, without actively waiting for CI completion. Pending automated qualification need not prevent preparation or implementation of a subsequent step, unless that step depends on the unverified behaviour. Resolve all relevant qualification before declaring the arc complete.

When C.I. fails, use the following strategies:

- Describe the failure concisely in a way that I can copy/paste into the original implementation chat.
- If the original implementation chat isn't available, prepare a narrowly-scoped corrective Step Specification.
- Or, incorporate the correction into the next step if the scope and architectural dependencies make that appropriate.

When the arc completes, close its GitHub issue and add a brief description of the work to `DEVELOPMENTMAP.md`, including changes to existing features, new features added, architectural changes and any key technical decisions and discoveries.

At my discretion, I may start a second arc within the same arc chat after the completion of an arc.

When a pull request is ready to merge pending C.I., and needs to be merged in order to begin the next slice on top of it, tell me to merge it when ready and then notify you. If there is nothing blocking the merge of pull request, proceed with the merge and tell me.

### Arc Workflow

1. Select arc: Read the roadmap and relevant architectural documents.
2. Discuss and design: Use the arc chat to establish semantics, architecture and constraints.
3. If there is not already one, create a GitHub Issue for the arc (the "Arc Issue").
4. Create a branch for the arc and push an empty commit ("Begin development: arc-name").
5. Create a pull request for development work.
6. Specify next step: Produce a Step Specification as a self-contained Markdown document.
7. Inspect the Completion Report and integrate the updates it describes to the state of the arc's development into the Arc Issue.
8. At logical scope boundaries (including the end of work on the arc), merge the PR (or wait until I merge it, if it is pending on CI completion), and then if further steps remain in the arc, push a new empty commit and start a new PR ("Continue development: arc-name").
9. Repeat steps 6, 7 and 8 until the arc is complete.
10. Verify integrated qualification, consolidate permanent architectural knowledge, and update the project-wide completion record.

## Step Implementation Instructions

These instructions apply when the chat is introduced with a Step Specification. If the chat did not start with a Step Specification, skip this section.

Make a note of the actual base commit observed at the start of implementation work, for inclusion in the Completion Report. If the observed base commit differs from the specified base commit, determine whether the intervening changes affect the assumptions of the Step Specification before proceeding.

Inspect the current implementation before making changes. Do not reopen settled architectural decisions unless the existing implementation exposes a substantive conflict with them or there are clear challenges to the established rationale.

If unresolved questions affecting required behaviour, architectural decisions, scope or acceptance criteria are identified, raise them before proceeding; I will in turn raise them on the Arc Direction chat and then return the resolution.

Implement the supplied step specification, starting with any prerequisite steps, subject to the standing repository instructions.

Keep work confined to the specified step. Do not implement subsequent steps or perform unrelated refactoring.

If the pull request is marked as a Draft, do not mark it Ready for review unless explicitly instructed.

Exercise independent judgement over ordinary implementation details. If a substantive architectural decision is required that has not been delegated, stop and discuss it with me before proceeding.

When appropriate, expand the test inventory and refine the exact test instructions based on the implementation.

Maintain a concise, durable record of significant discoveries, decisions, implementation progress and qualification results outside the conversation, normally in the associated GitHub PR description. Update this record at meaningful checkpoints so that work can be resumed without access to the conversation. Preserve the current status of outstanding qualification tests.
If manual testing is required to qualify changes, give specific testing instructions and track the completion of testing until all manual tests have either passed, been obviated, or accepted in a failing state (provide rationale).

When implementation and manual qualification are complete, and all automated qualification that can reasonably be performed directly has been performed, prepare and attach a Markdown Completion Report. Do not wait for outstanding CI runs. Identify pending automated qualification, per the Completion Report Template (below). Use the exact same arc name as in the Step Specification. The Completion Report is intended to act as a delta in project knowledge, not a restatement of the Step Specification or existing project knowledge.  Do not update the project-wide arc completion record or proceed to the next step.

If the step is blocked or otherwise unable to reach its normal completion criteria, explain the condition and offer to prepare a Completion Report for the incomplete state.

If I ask you to continue work beyond the scope of the step, do not proceed with the work, and remind me to return to the Arc Direction chat.

# Templates

## Step Specification Template

    Step Specification
    Arc: Arc name
    Step: 3

    # Objective
    What this step is intended to accomplish and why.

    # Starting state
    Branch: branch-name
    Commit: base-commit-hash
    PR: pull-request-number

    # Prerequisite steps
    Any non-implementation steps to be performed before implementation work.

    # Required reading
    Specific paths in the repository and relevant source-code entrypoints.

    # Architectural decisions
    Relevant architectural decisions that have already been decided, along with brief rationale.

    # Requirements and invariants
    Specify the required behaviour and any existing behaviour that must be preserved, as well as any performance constraints, compatibility requirements and known edge cases.

    # Scope boundaries
    Identify limits to the changes for this step, including where changes are primarily expected, and where changes should not be made.

    # Delegated decisions
    Identify areas in which the implementation agent is expected to possibly exercise its own judgment.

    # Qualification
    Identify automated tests that must be implemented and numerical verification that must be performed to consider the step complete.

    # Acceptance criteria
    Identify the specific elements of implementation and/or specific outcomes that must have been achieved in order to consider the step complete.

    # Escalation policy
    Reminder to stop and consult the user if the implementation reveals a need to change an established architectural decision.

## Completion Report Template

    Completion Report
    Arc: Arc name
    Step: 3

    # Outcome / Implementation Summary
    One of these, if applicable: Completed, completed subject to automated qualification, awaiting manual qualification, partially completed, blocked.
    Otherwise, describe the details of the outcome in enough detail for the Arc Direction to determine the next step. Include a concise description of the resulting implementation, including noteworthy changes to interfaces, data structures and subsystem boundaries.

    # Repository state
    Branch: branch-name
    Observed base commit: commit-hash
    Commit: commit-hash 
    Commit: commit-hash 
    (list of all commits added in the implementation of the step)

    # Decisions made
    Significant decisions made during implementation, including rationale.

    # Deviations from specification
    Anything that differs from the original instructions.

    # Automated qualification
    Summary of automated testing changes, including changes to existing tests and a list of pending tests.
    Identify outstanding qualification, including pending CI runs and their associated commits. Distinguish tests that passed, failed, were skipped, have not been executed, or are awaiting results.

    # Manual qualification
    List of manual qualification tests and recorded results.

    # Discoveries relevant to subsequent steps
    Newly-identified constraints, opportunities or architectural implications.

    # Outstanding work
    Within the scope of this step, any known limitations, deferred issues and unresolved questions.

