# Overview

This project (Rocky) is a 3D geospatial rendering engine. It renders 3D maps and globes complete with 
imagery, elevation, and GIS feature data.

The underlying rendering engine is VulkanSceneGraph (VSG) which itself is based on Vulkan.

Performance and scalability (e.g., handling huge amounts of data) are of paramout importance.
Geospatial accurancy and precision are also high priority.


# Subagent Coordination

Use subagents for substantial tasks when independent work can proceed in parallel. Keep small or tightly
coupled changes with the primary agent. Follow explicit user instructions on delegation and model choice.

## Work allocation

- The primary agent owns architecture, requirements interpretation, shared interfaces, integration and final validation.
- When useful, start two subagents in parallel. Give one a bounded implementation task and the other independent
  verification. The verifier derives acceptance criteria from the requirements and checks failure modes and edge cases.
- Add a specialist only for distinct work such as profiling, MISRA analysis or requirements traceability.
- Give each agent a precise objective, relevant context, owned files, constraints and acceptance criteria.
  Assign one writer per file. Agree on shared interfaces before editing and coordinate changes through the primary agent.
- Reuse agents for related follow-ups. Give unrelated tasks a focused handoff to avoid duplicating investigation.
- All project instructions apply to subagents. Only the primary agent commits, pushes or deploys unless explicitly
  delegated. Preserve the test and commit rules below.

## Model selection and cost efficiency

Choose the least expensive available model that can reliably complete the task. Use the project roles in
`.codex/agents/` when available. For clients without roles, request the corresponding model explicitly if supported.

- `explorer` uses GPT-6 Luna (`gpt-6-luna`) for read-only searches, code exploration and log summaries.
- `lightweight` uses Luna for documentation, mechanical edits and simple test generation.
- `default` and `worker` use GPT-6.2 Sol (`gpt-6.2-sol`) with medium reasoning for general engineering,
  implementation, debugging, profiling, testing and routine review.
- `design_reviewer` uses GPT-6.3 Astra (`gpt-6.3-astra`) with high reasoning for architecture, difficult algorithms,
  unresolved investigations and safety-critical design reviews.

Escalate to a more capable role with a short summary of evidence, attempted approaches and open questions.
Prioritize correctness and verification quality over cost.

## Shared resources and verification

- Serialize work in each build directory. Use separate build directories for concurrent builds.
- Assign one operator at a time to the Radxa board, display and running demo. Prepare host-side work in parallel.
  Keep competing workloads off the board during timing measurements.
- For safety-relevant changes, request an independent review of requirement coverage, fixed memory budgets,
  timing bounds, concurrency, numerical accuracy and failure handling. Use an independent reference where practical.
  Agent review alone does not establish formal verification independence under DO-178C.
- Each subagent reports changed files, checks performed, measured results, assumptions and unresolved risks.
  The primary agent reviews the combined diff, resolves conflicts, validates the integrated result and records
  incremental commits when requested.

# Building

This project uses CMake to build.
Do not attempt to figure out how to build this project on your own.  Use these instructions.
In a worktree, put the build folder wherever you want.
The build folder is (usually) in ../build (but the user MAY have overridden that with the bootstrap script).
Out-of-source builds are preferred.

To configure this project you can run this from the root folder:
```
build/configure.bat
```
This will create an out of source cmake build in a directory called "../build".

To build the project run this command from the root folder:
```
build/build.bat
```
Keep in mind that it could take a long time to build the project from scratch.


# Coding Standards

Code shall be C++17 compliant.
Code needs to build on various platforms, so don't write code for which MSVC has "relaxed rules".
Indent with 4 spaces. No tabs. Line break at 128 characters.
New code should use the same EOL style (CRLF versus LF) as the existing code in the same file. When in doubt, or for new files, prefer CRLF.
Increment the PROJECT_VERSION_ABI variable in CMakeLists.txt when appropriate.

# Local CI

Run the relevant CI checks locally during development. Use the same commands and pinned tools as the
repository workflows where available. Do not push or dispatch a GitHub Actions run just to test a change.
Report the checks run, their results and any hosted steps that were not reproduced locally.
Use [local CI](docs/design/avionics/local-ci.md) in the RK3588 devcontainer. Run `bash build/local-ci.sh quick`
while editing and `bash build/local-ci.sh full` before merging. Set `ROCKY_CI_BASE` to include committed work.
Use the hardware tier for isolated board measurements. Report emulated skips separately from native results.

# Avionics requirements

For ongoing avionics development, check the [engineering roadmap](docs/design/avionics/engineering-roadmap.md)
for the current resume point, open investigations and links to benchmark evidence.

For every avionics change, apply the [requirements change policy](requirements/README.md).
Identify affected record IDs, failure effects and verification plans before implementation, or explain
why there is no requirements impact. Preserve the separation between system outcomes, interfaces,
software HLRs and LLRs, architecture, trials, verification plans and execution evidence.
Never turn a demo setting, benchmark condition or implementation task into a system requirement.
Use one observable obligation per stable ID and state a measurable acceptance criterion or controlled rule.
Keep original IDs and trace links. Return derived behavior to system and safety review.
Do not approve records, close unresolved decisions or mark verification complete on the strength of a demo.

Formal StrictDoc sources live under `requirements/`. Supporting engineering rationale belongs under
`docs/design/avionics/`. Never edit generated review HTML. Run the following before completing a
requirements change, using the comparison revision from before the change if already committed.

```sh
python build/export-avionics-review.py --base HEAD
```

This includes the policy check and a fresh linked export. Fix failures at their source. Do not waive
a check, regenerate the migration index or change a validation rule merely to make a change pass.
Review meaning, allocation, independence, feasibility and evidence separately from automated checks.

# Static analysis

Use the [Radxa analysis workflow](docs/design/avionics/static-analysis.md) in the RK3588 devcontainer.
After the documented Release builds, use `bash build/analyze-radxa.sh scan path/to/file.cpp` for quick feedback.
Use `bash build/analyze-radxa.sh check` for the full pre-merge gate, including changes to headers or build settings.
Report skipped or failed tools and newly introduced High or Critical findings. Keep baseline changes separate
from implementation changes. Do not blanket-suppress findings or claim MISRA compliance from these tools.

# Tests

Only add or update tests for code utilities or fundamental features. Ask become committing them.
When creating tests for regression testing on bugs, it's OK to write and use these, but keep them transient unless told otherwise.

# Documentation

Document every new function with a concise comment describing its purpose and,
where relevant, its ownership, threading, preconditions, and failure behavior.
Include new helpers and test/benchmark functions; explain non-obvious reasoning
instead of merely restating the function name.

Design documentation (e.g., Codex's md files) should be stored in docs/design. The agent should
notify us of new design docs that need adding to git.
