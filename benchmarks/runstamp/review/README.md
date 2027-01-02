# Gaia Council review of the run recording design

## R1 outcome

**Not approved: 3 approve, 5 reject.** The 7/8 threshold requires 7 approvals. The human decision is pending.

The motion asked whether to adopt the design as the standard for recording WAI test runs and hand the recorder contract to the capture host. Eight council seats assessed it in separate invocations before seeing one another's answers, and three nonvoting Prometheus reviewers then challenged the result. All eleven ran on the same model with the same evidence, so their judgments may be correlated. No authenticated ballots were cast, and the outcome grants no authority.

- Motion, evidence hashes, and the frozen R1 evidence: `r1/`
- Ballots and decision record in the draft Gaia 0.1.0 contracts: `r1/ballots.json`, `r1/decision.json`. `submitted_at` is the time the ballots were collected.
- Individual assessments: `benchmarks/content/persona-outputs/2027-01-02-wai-runstamp-r1-*`
- Council definitions: `IngeniiImperator/Gaia-council` at `c9b34f3`.

| Seat | Response |
|---|---|
| Hephaestus, Demeter, Artemis | approve, with conditions |
| Gaia, Atlas, Hermes, Athena, Apollo | reject |

## Findings and what changed in R2

| Finding | Raised by | R2 change |
|---|---|---|
| Runs were not tied to the code that ran | Gaia, Atlas, Hermes, Athena, Apollo, Hephaestus, P1 | Build-time record of source digests, compiler, flags, and commit. Each run keeps its binary, source snapshot, and host scripts. The Makefile now tracks headers. |
| No public way to resolve a run ID | Gaia, Athena | `runstamp.py export` copies a reviewed record to `benchmarks/runstamp/runs/<run_id>/`. |
| Unmeasured stamp cost inside timed work | Seven seats | Stamp cost is timed separately, excluded from measured work, and reported. Only changed cells are redrawn. |
| Collected results not checked for the run ID | Apollo | Mismatched results fail the run. |
| No retries; partial recordings counted as complete | Atlas, Hephaestus, Demeter, P2 | Start and stop retry, a lost start is cleaned up, and only `stop_reason: requested` counts as recorded. |
| Contract said captions never reach `clean.mp4` | Hermes, Athena, Apollo, Artemis | Contract now says console-drawn captions remain in it. |
| Captions cut off on the console | Hermes | Two caption rows and a shared 110-character limit. |
| Stale or foreign captions could replay | Artemis | The first successful fetch only sets the cursor, and captions are scoped to a run. |
| Clock sampled before upload | Hermes, Apollo | Network and demo runs resync after launch. Quick and GX runs still lag by the transfer time. |
| Missing limits for storage, crashes, clock, and dropped frames | Atlas, Apollo, Demeter, Artemis | Added to the R2 contract with acceptance checks. |
| Footage before launch and after exit is captured | P2 | Owner review before publication. Automatic trimming is not implemented. |
| The motion bundled adoption with a pilot handoff | P3 | R2 is scoped as a pilot of at most 10 runs. |

## Still open

R2 has not been reviewed by the council. The stamp has since run once on the Wii at 0.23 ms per frame. The capture host has since built the recorder. The next review should ask only whether to run the bounded pilot. Adoption should be a later vote with thresholds fixed in advance.
