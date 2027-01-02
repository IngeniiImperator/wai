---
title: "Run stamp R1: Prometheus P2 (moderate)"
slug: "2027-01-02-wai-runstamp-r1-10-prometheus-p2"
date: "2027-01-02"
persona_slug: "prometheus-p2"
persona_role: "Nonvoting oversight"
output_type: review
session_id: "wai-runstamp-r1"
session_index: "10"
invoked_by: "Syntaxis"
model: "Grok 5"
model_run_date: "2027-01-02"
prompt_ref: "IngeniiImperator/Gaia-council@c9b34f3"
status: draft
human_reviewed: false
tags: [gaia-council, runstamp, review]
---

# Run stamp R1: Prometheus P2 (moderate)

**Severity:** moderate

**Finding.** In wai_runstamp_r1 revision 1, every recording includes screens from outside the program under test. `Run` starts capture before `wiiload`, which can retry for about nine minutes, and ADR-020 deliberately stamps "screens the project does not control." If a start response is lost, the controller reports running without video while capture may continue for 60 minutes and be kept indefinitely. The council treated that as lost capacity or storage and focused privacy concerns on captions. The contract offers only complete raw captures, so unrelated console screens can be published.

**Required test.** Add a release copy limited to the intended program's frames. Show a distinctive marker on the Homebrew Channel, delay launch, and exit the program before recording stops. Confirm the marker is in the raw capture and absent from every release frame. Then drop one start response and confirm the orphaned recording stops promptly and is logged.

Separate agent invocation `936caa74-c0aa-4ce1-beba-2c9268442875` on a shared model. Nonvoting.
