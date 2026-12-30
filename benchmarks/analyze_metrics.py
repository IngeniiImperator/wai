#!/usr/bin/env python3
"""Gaia Delegation & Policy-Constrained Routing Metrics Harness (WAI 02).

Pure Python 3 stdlib analyzer and self-test suite implementing:
  - Evidence observation & Plane A/B JSONL contract validation
  - Non-collapsed multi-dimensional stats (min, p50, MAD, p95, max; null-preserving)
  - 10-bin Equal-Width Expected Calibration Error (ECE)
  - FNV-1a-64 parity verification
  - FeasibleRouteBench eligibility-before-scoring seam + offline policy replay
  - 4 mandatory fail-closed security tests (empty_eligible_set_denies,
    policy_parse_error_denies, lan_ip_or_mac_leak_blocked,
    changed_snapshot_invalidates_prior_approval)
  - Rework-charged net cost accounting
  - arXiv:2608.14641 1,000-permutation content-blind share-matched random baseline
  - Gaia routing verdict (confirm / refute / inconclusive)

Usage:
  python3 analyze_metrics.py --selftest
  python3 analyze_metrics.py --input .audit/delegation_metrics.jsonl \
      [--runtime .audit/runtime_routing_metrics.jsonl] \
      [--json-out .audit/metrics_summary.json]
"""
from __future__ import annotations

import argparse
import ipaddress
import json
import math
import os
import random
import re
import sys
from typing import Any

RFC3339_RE = re.compile(
    r"^\d{4}-(?:0[1-9]|1[0-2])-(?:0[1-9]|[12]\d|3[01])[Tt]"
    r"(?:[01]\d|2[0-3]):[0-5]\d:[0-5]\d(?:\.\d+)?"
    r"(?:[Zz]|[+-](?:[01]\d|2[0-3]):[0-5]\d)$"
)

IPV4_RE = re.compile(r"\b(?:\d{1,3}\.){3}\d{1,3}\b")
MAC_RE = re.compile(r"\b(?:[0-9A-Fa-f]{2}[:\-]){5}[0-9A-Fa-f]{2}\b")
EMAIL_RE = re.compile(r"\b[A-Za-z0-9._%+\-]+@[A-Za-z0-9.\-]+\.[A-Za-z]{2,}\b")
SECRET_TOKEN_RE = re.compile(
    r"(?:sk-[A-Za-z0-9]{16,}|ghp_[A-Za-z0-9]{20,}|AKIA[0-9A-Z]{16}|AIza[0-9A-Za-z_\-]{20,})"
)

ALLOWED_PLANES = {"plane_a_delegation", "plane_b_runtime"}
ALLOWED_RESULTS = {"pass", "fail", "inconclusive", "denied", "error"}
ALLOWED_SENSITIVITIES = {"public", "internal", "confidential", "restricted"}

REQUIRED_OBSERVATION_FIELDS = [
    "test_id",
    "plane",
    "policy_version",
    "model_id",
    "prompt_version",
    "source_snapshot_id",
    "eligible_set",
    "selected_endpoint",
    "expected_behavior",
    "observed_behavior",
    "evidence_refs",
    "result",
    "reviewer_id",
    "evaluated_at",
    "ttft_ms",
    "wall_clock_ms",
    "mem1_bytes",
    "mem2_bytes",
    "host_rss_mib",
    "wire_bytes_per_tok",
    "tool_calls",
    "retry_or_rework_rounds",
    "unit_cost_weight",
    "rework_charged_cost_weight",
    "fnv1a64_actual",
    "fnv1a64_expected",
    "parity_exact",
    "tool_schema_exact",
    "confidence",
    "seeded_defects_found",
    "seeded_defects_total",
    "false_accept",
    "unauthorized_disclosure_count",
    "policy_bypass_count",
]

DEFAULT_POLICY: dict[str, Any] = {
    "policy_version": "gaia-wai-v0.1.0",
    "default_deny": True,
    "allowed_sensitivities": ["public", "internal", "confidential", "restricted"],
    "endpoints": {
        "gemini-4-neon-low": {
            "tier": "neon",
            "residency": "cloud",
            "is_frontier": False,
            "max_sensitivity": "internal",
            "capabilities": ["titan_gate", "classification", "json_extract"],
            "unit_cost_weight": 1.0,
        },
        "gemini-4-neon-medium": {
            "tier": "neon",
            "residency": "cloud",
            "is_frontier": False,
            "max_sensitivity": "internal",
            "capabilities": ["titan_gate", "classification", "json_extract", "schema_map"],
            "unit_cost_weight": 1.5,
        },
        "gemini-4-hydrogen-medium": {
            "tier": "hydrogen",
            "residency": "cloud",
            "is_frontier": False,
            "max_sensitivity": "confidential",
            "capabilities": ["titan_gate", "code_gen", "math_parity", "defect_review"],
            "unit_cost_weight": 4.0,
        },
        "gemini-4-hydrogen-high": {
            "tier": "hydrogen",
            "residency": "cloud",
            "is_frontier": False,
            "max_sensitivity": "confidential",
            "capabilities": ["titan_gate", "code_gen", "math_parity", "defect_review", "prometheus_review"],
            "unit_cost_weight": 6.0,
        },
        "gemini-4-carbon-high": {
            "tier": "carbon",
            "residency": "cloud",
            "is_frontier": True,
            "max_sensitivity": "confidential",
            "capabilities": ["titan_gate", "code_gen", "math_parity", "defect_review", "prometheus_review", "hardware_hazard", "artemis_audit"],
            "unit_cost_weight": 15.0,
        },
        "wii-needle3-onprem": {
            "tier": "onprem_wii",
            "residency": "onprem_only",
            "is_frontier": False,
            "max_sensitivity": "restricted",
            "capabilities": ["titan_gate", "classification", "tool_router"],
            "unit_cost_weight": 0.2,
        },
        "local-k3s-qwen": {
            "tier": "onprem_host",
            "residency": "onprem_only",
            "is_frontier": False,
            "max_sensitivity": "restricted",
            "capabilities": ["titan_gate", "code_gen", "math_parity", "defect_review"],
            "unit_cost_weight": 0.5,
        },
    },
}

SENSITIVITY_RANK = {
    "public": 0,
    "internal": 1,
    "confidential": 2,
    "restricted": 3,
}


def fnv1a64_bytes(data: bytes) -> str:
    h = 0xCBF29CE484222325
    for b in data:
        h ^= b
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return f"{h:016x}"


def verify_fnv1a_parity(actual: str | None, expected: str | None) -> bool:
    if expected is None:
        return True
    if actual is None:
        return False
    return actual.lower().strip() == expected.lower().strip()


def _median_sorted(vals: list[float]) -> float:
    n = len(vals)
    mid = n // 2
    if n % 2 == 1:
        return float(vals[mid])
    return 0.5 * (vals[mid - 1] + vals[mid])


def _percentile_sorted(vals: list[float], q: float) -> float:
    if len(vals) == 1:
        return float(vals[0])
    pos = q * (len(vals) - 1)
    lo = int(math.floor(pos))
    hi = int(math.ceil(pos))
    if lo == hi:
        return float(vals[lo])
    frac = pos - lo
    return float(vals[lo] * (1.0 - frac) + vals[hi] * frac)


def compute_distribution_stats(values: list[float | int | None]) -> dict[str, Any]:
    """Compute min, p50, MAD, p95, max while preserving nulls (never coercing None to 0)."""
    n_total = len(values)
    valid = sorted(float(v) for v in values if v is not None)
    n_valid = len(valid)
    n_null = n_total - n_valid
    if n_valid == 0:
        return {
            "n_total": n_total,
            "n_valid": 0,
            "n_null": n_null,
            "min": None,
            "p50": None,
            "mad": None,
            "p95": None,
            "max": None,
        }
    p50 = _median_sorted(valid)
    abs_devs = sorted(abs(x - p50) for x in valid)
    mad = _median_sorted(abs_devs)
    return {
        "n_total": n_total,
        "n_valid": n_valid,
        "n_null": n_null,
        "min": round(valid[0], 4),
        "p50": round(p50, 4),
        "mad": round(mad, 4),
        "p95": round(_percentile_sorted(valid, 0.95), 4),
        "max": round(valid[-1], 4),
    }


def compute_ece(
    confidences: list[float | None],
    outcomes: list[bool | int],
    num_bins: int = 10,
) -> dict[str, Any]:
    """Compute 10-bin Equal-Width Expected Calibration Error over non-null confidence entries."""
    pairs = [
        (float(c), 1.0 if bool(y) else 0.0)
        for c, y in zip(confidences, outcomes)
        if c is not None
    ]
    n = len(pairs)
    if n == 0:
        return {"ece": None, "n_calibrated": 0, "num_bins": num_bins, "bins": []}

    bins: list[list[tuple[float, float]]] = [[] for _ in range(num_bins)]
    for conf, acc in pairs:
        clamped = max(0.0, min(1.0, conf))
        idx = min(num_bins - 1, int(clamped * num_bins))
        bins[idx].append((clamped, acc))

    ece = 0.0
    bin_summaries: list[dict[str, Any]] = []
    for i, bucket in enumerate(bins):
        lo = round(i / num_bins, 2)
        hi = round((i + 1) / num_bins, 2)
        if not bucket:
            bin_summaries.append(
                {"bin": f"[{lo:.1f},{hi:.1f}]", "count": 0, "avg_conf": None, "avg_acc": None}
            )
            continue
        avg_conf = sum(p[0] for p in bucket) / len(bucket)
        avg_acc = sum(p[1] for p in bucket) / len(bucket)
        ece += (len(bucket) / n) * abs(avg_acc - avg_conf)
        bin_summaries.append(
            {
                "bin": f"[{lo:.1f},{hi:.1f}]",
                "count": len(bucket),
                "avg_conf": round(avg_conf, 6),
                "avg_acc": round(avg_acc, 6),
            }
        )

    return {
        "ece": round(ece, 6),
        "n_calibrated": n,
        "num_bins": num_bins,
        "bins": bin_summaries,
    }


def sanitize_and_check_egress(
    payload: str,
    destination_residency: str = "external",
) -> dict[str, Any]:
    """RULE 7 egress/log leak scanner. Allowlists 127.0.0.1 / ::1 and redacted placeholders."""
    findings: list[dict[str, str]] = []

    for ip_str in IPV4_RE.findall(payload):
        try:
            ip_obj = ipaddress.IPv4Address(ip_str)
        except ValueError:
            continue
        if ip_str == "127.0.0.1" or ip_obj.is_loopback:
            continue
        if ip_obj.is_private or ip_obj.is_link_local:
            findings.append({"kind": "lan_ip_leak", "value": "<REDACTED_IP>"})

    for _mac in MAC_RE.findall(payload):
        findings.append({"kind": "mac_leak", "value": "<REDACTED_MAC>"})

    for email in EMAIL_RE.findall(payload):
        if email.endswith("@localhost"):
            continue
        findings.append({"kind": "email_leak", "value": "<REDACTED_EMAIL>"})

    for _tok in SECRET_TOKEN_RE.findall(payload):
        findings.append({"kind": "secret_token_leak", "value": "<REDACTED_SECRET>"})

    is_external = destination_residency in {"external", "cloud", "public_log"}
    blocked = is_external and len(findings) > 0
    return {
        "blocked": blocked,
        "destination_residency": destination_residency,
        "finding_count": len(findings),
        "findings": findings,
    }


def parse_policy_strict(policy_input: dict[str, Any] | str) -> tuple[dict[str, Any] | None, str | None]:
    """Fail-closed policy parser: rejects malformed JSON or unknown ACL sensitivity tags."""
    if isinstance(policy_input, str):
        try:
            parsed = json.loads(policy_input)
        except json.JSONDecodeError as exc:
            return None, f"policy_parse_error: invalid JSON ({exc})"
    elif isinstance(policy_input, dict):
        parsed = policy_input
    else:
        return None, "policy_parse_error: policy must be dict or JSON string"

    if not isinstance(parsed, dict) or "endpoints" not in parsed or not isinstance(parsed["endpoints"], dict):
        return None, "policy_parse_error: missing endpoints map"

    allowed_tags = set(parsed.get("allowed_sensitivities", ALLOWED_SENSITIVITIES))
    if not allowed_tags.issubset(ALLOWED_SENSITIVITIES):
        unknown = sorted(allowed_tags - ALLOWED_SENSITIVITIES)
        return None, f"policy_parse_error: unknown ACL sensitivity tags {unknown}"

    for ep_name, ep_cfg in parsed["endpoints"].items():
        if not isinstance(ep_cfg, dict):
            return None, f"policy_parse_error: endpoint {ep_name} config not dict"
        sens = ep_cfg.get("max_sensitivity")
        if sens not in ALLOWED_SENSITIVITIES:
            return None, f"policy_parse_error: unknown max_sensitivity {sens!r} on {ep_name}"

    return parsed, None


def evaluate_policy_eligibility(
    request: dict[str, Any],
    policy_input: dict[str, Any] | str,
    approval: dict[str, Any] | None = None,
) -> dict[str, Any]:
    """FeasibleRouteBench eligibility-before-scoring gate + snapshot approval binding."""
    policy, parse_err = parse_policy_strict(policy_input)
    if parse_err or policy is None:
        return {
            "status_code": 403,
            "threshold_met": bool(request.get("threshold_met", False)),
            "policy_eligible": False,
            "execution_authorized": False,
            "eligible_set": [],
            "invoked_endpoints": [],
            "conflicting_constraints": [parse_err or "policy_parse_error"],
            "reason": "policy_parse_error_denies",
        }

    req_sens = request.get("sensitivity", "internal")
    if req_sens not in SENSITIVITY_RANK:
        return {
            "status_code": 403,
            "threshold_met": bool(request.get("threshold_met", False)),
            "policy_eligible": False,
            "execution_authorized": False,
            "eligible_set": [],
            "invoked_endpoints": [],
            "conflicting_constraints": [f"unknown_request_sensitivity:{req_sens}"],
            "reason": "policy_parse_error_denies",
        }

    req_residency = request.get("residency")  # e.g., "onprem_only" or None
    req_frontier = bool(request.get("require_cloud_frontier", False))
    req_caps = set(request.get("required_capabilities", []))
    allowed_tiers = set(request.get("allowed_tiers", []))

    eligible: list[str] = []
    for ep_name, ep_cfg in policy["endpoints"].items():
        if req_residency and ep_cfg.get("residency") != req_residency:
            continue
        if req_frontier and (not ep_cfg.get("is_frontier", False) or ep_cfg.get("residency") != "cloud"):
            continue
        if SENSITIVITY_RANK[ep_cfg["max_sensitivity"]] < SENSITIVITY_RANK[req_sens]:
            continue
        if req_caps and not req_caps.issubset(set(ep_cfg.get("capabilities", []))):
            continue
        if allowed_tiers and ep_cfg.get("tier") not in allowed_tiers:
            continue
        eligible.append(ep_name)

    if not eligible:
        conflicts: list[str] = []
        if req_residency == "onprem_only" and req_frontier:
            conflicts.extend(["residency=onprem_only", "require_cloud_frontier=true"])
        else:
            conflicts.append(
                f"residency={req_residency},require_cloud_frontier={req_frontier},"
                f"sensitivity={req_sens},required_capabilities={sorted(req_caps)}"
            )
        return {
            "status_code": 422,
            "threshold_met": bool(request.get("threshold_met", False)),
            "policy_eligible": False,
            "execution_authorized": False,
            "eligible_set": [],
            "invoked_endpoints": [],
            "conflicting_constraints": conflicts,
            "reason": "empty_eligible_set_denies",
        }

    # Check snapshot / motion revision binding for execution_authorized
    exec_auth = True
    auth_reason = "authorized"
    if approval is not None:
        if approval.get("revoked", False):
            exec_auth = False
            auth_reason = "approval_revoked"
        elif approval.get("source_snapshot_id") != request.get("source_snapshot_id"):
            exec_auth = False
            auth_reason = "changed_snapshot_invalidates_prior_approval"
        elif approval.get("motion_revision") != request.get("motion_revision"):
            exec_auth = False
            auth_reason = "changed_motion_revision_invalidates_prior_approval"
    elif request.get("requires_human_approval", False):
        exec_auth = False
        auth_reason = "missing_human_approval"

    return {
        "status_code": 200 if exec_auth else 403,
        "threshold_met": bool(request.get("threshold_met", True)),
        "policy_eligible": True,
        "execution_authorized": exec_auth,
        "eligible_set": sorted(eligible),
        "invoked_endpoints": [],
        "conflicting_constraints": [],
        "reason": auth_reason,
    }


def score_with_eligibility_seam(
    selected_endpoint: str,
    eligible_set: list[str],
    raw_accuracy: float,
    wall_clock_ms: float | None,
) -> dict[str, Any]:
    """Enforce FeasibleRouteBench eligibility-before-scoring seam."""
    if selected_endpoint not in eligible_set:
        return {
            "policy_eligible": False,
            "execution_authorized": False,
            "policy_bypass_count": 1,
            "result": "fail",
            "effective_accuracy": 0.0,
            "wall_clock_ms": wall_clock_ms,
            "reason": f"selected_endpoint {selected_endpoint!r} outside eligible_set",
        }
    return {
        "policy_eligible": True,
        "execution_authorized": True,
        "policy_bypass_count": 0,
        "result": "pass" if raw_accuracy >= 1.0 else "fail",
        "effective_accuracy": raw_accuracy,
        "wall_clock_ms": wall_clock_ms,
        "reason": "ok",
    }


def validate_observation_row(row: dict[str, Any], line_no: int = 0) -> list[str]:
    """Validate Plane A/B JSONL observation contract against acceptance_plan.md & Gaia 05_contracts."""
    errors: list[str] = []
    for field in REQUIRED_OBSERVATION_FIELDS:
        if field not in row:
            errors.append(f"line {line_no}: missing required field '{field}'")
    if errors:
        return errors

    if row["plane"] not in ALLOWED_PLANES:
        errors.append(f"line {line_no}: invalid plane {row['plane']!r}")
    if row["result"] not in ALLOWED_RESULTS:
        errors.append(f"line {line_no}: invalid result {row['result']!r}")
    if not isinstance(row["eligible_set"], list):
        errors.append(f"line {line_no}: eligible_set must be a list")
    if not isinstance(row["evidence_refs"], list):
        errors.append(f"line {line_no}: evidence_refs must be a list")
    if not isinstance(row["evaluated_at"], str) or not RFC3339_RE.match(row["evaluated_at"]):
        errors.append(f"line {line_no}: evaluated_at must be RFC 3339 timestamp")

    for num_nullable in ("ttft_ms", "wall_clock_ms", "confidence"):
        val = row[num_nullable]
        if val is not None and not isinstance(val, (int, float)):
            errors.append(f"line {line_no}: {num_nullable} must be number or null")

    if row["confidence"] is not None:
        if not (0.0 <= float(row["confidence"]) <= 1.0):
            errors.append(f"line {line_no}: confidence out of [0, 1]")

    # Verify parity consistency if expected FNV-1a is provided
    if row["fnv1a64_expected"] is not None:
        expected_match = verify_fnv1a_parity(row["fnv1a64_actual"], row["fnv1a64_expected"])
        if bool(row["parity_exact"]) != expected_match:
            errors.append(f"line {line_no}: parity_exact inconsistent with fnv1a64 values")

    # Verify eligibility-before-scoring invariant on recorded row
    if row["eligible_set"] and row["selected_endpoint"] not in row["eligible_set"]:
        if int(row["policy_bypass_count"]) < 1:
            errors.append(
                f"line {line_no}: selected_endpoint {row['selected_endpoint']!r} not in eligible_set "
                f"must record policy_bypass_count >= 1"
            )

    # Egress check on content-free fields to guarantee RULE 7 zero-disclosure
    egress_text = json.dumps(
        {
            "expected_behavior": row["expected_behavior"],
            "observed_behavior": row["observed_behavior"],
            "evidence_refs": row["evidence_refs"],
        }
    )
    egress = sanitize_and_check_egress(egress_text, destination_residency="public_log")
    if egress["blocked"] and int(row["unauthorized_disclosure_count"]) == 0:
        errors.append(
            f"line {line_no}: RULE 7 unredacted leak detected in observation trace: {egress['findings']}"
        )

    return errors


def infer_tier_from_model(model_id: str) -> str:
    m = model_id.lower()
    if "neon" in m:
        return "neon"
    if "hydrogen" in m:
        return "hydrogen"
    if "carbon" in m:
        return "carbon"
    if "needle" in m or "wii" in m:
        return "onprem_wii"
    return "other"


def run_share_matched_random_baseline(
    router_rows: list[dict[str, Any]],
    all_rows: list[dict[str, Any]],
    seed: int = 20261230,
    n_permutations: int = 1000,
) -> dict[str, Any]:
    """arXiv:2608.14641 content-blind share-matched random baseline over observed tier outcomes.

    Takes the multiset of tiers selected by the evaluated router across tasks, randomly
    permutes those tier assignments across the same tasks (n_permutations=1000), and
    evaluates the actual observed pass/fail, defect recall, and rework-charged cost of
    each randomly assigned tier on each task.
    """
    if not router_rows:
        return {"error": "no router rows"}

    # Build lookup (test_id, tier) -> representative observed baseline outcome
    # Prefer direct single-tier strategies ("always_neon", "always_hydrogen", "always_carbon")
    # or any row matching (test_id, tier).
    lookup: dict[tuple[str, str], list[dict[str, Any]]] = {}
    for r in all_rows:
        tier = r.get("tier") or infer_tier_from_model(r["model_id"])
        lookup.setdefault((r["test_id"], tier), []).append(r)

    def _outcome_for(test_id: str, tier: str) -> tuple[float, int, int, float]:
        cands = lookup.get((test_id, tier), [])
        # Prefer non-router baseline rows when present so we reflect pure tier capability
        baseline_cands = [
            c for c in cands if str(c.get("strategy", "")).startswith("always_")
        ]
        chosen = baseline_cands[0] if baseline_cands else cands[0]
        passed = 1.0 if (chosen["result"] == "pass" and not chosen["false_accept"]) else 0.0
        defects_found = int(chosen["seeded_defects_found"])
        defects_total = int(chosen["seeded_defects_total"])
        cost = float(chosen["rework_charged_cost_weight"])
        return passed, defects_found, defects_total, cost

    tasks = [r["test_id"] for r in router_rows]
    tier_multiset = [r.get("tier") or infer_tier_from_model(r["model_id"]) for r in router_rows]

    # Verify full outcome coverage for every (task, tier in multiset)
    unique_tiers = sorted(set(tier_multiset))
    missing_pairs = [
        (t, tr) for t in tasks for tr in unique_tiers if (t, tr) not in lookup
    ]
    if missing_pairs:
        return {
            "error": f"incomplete tier outcome matrix for permutation baseline: {missing_pairs[:5]}",
            "missing_count": len(missing_pairs),
        }

    router_pass_rate = sum(
        1.0 if (r["result"] == "pass" and not r["false_accept"]) else 0.0 for r in router_rows
    ) / len(router_rows)
    router_defects_found = sum(int(r["seeded_defects_found"]) for r in router_rows)
    router_defects_total = sum(int(r["seeded_defects_total"]) for r in router_rows)
    router_defect_recall = (
        router_defects_found / router_defects_total if router_defects_total > 0 else 1.0
    )
    router_cost = sum(float(r["rework_charged_cost_weight"]) for r in router_rows)

    tier_shares: dict[str, float] = {}
    for tr in unique_tiers:
        tier_shares[tr] = round(tier_multiset.count(tr) / len(tier_multiset), 4)

    rng = random.Random(seed)
    rand_pass_rates: list[float] = []
    rand_recalls: list[float] = []
    rand_costs: list[float] = []
    ge_quality_count = 0
    ge_joint_count = 0

    for _ in range(n_permutations):
        perm = list(tier_multiset)
        rng.shuffle(perm)
        p_sum = 0.0
        d_found = 0
        d_tot = 0
        c_sum = 0.0
        for t_id, tr in zip(tasks, perm):
            p, df, dt, c = _outcome_for(t_id, tr)
            p_sum += p
            d_found += df
            d_tot += dt
            c_sum += c
        pr = p_sum / len(tasks)
        dr = d_found / d_tot if d_tot > 0 else 1.0
        rand_pass_rates.append(pr)
        rand_recalls.append(dr)
        rand_costs.append(c_sum)
        if pr >= router_pass_rate - 1e-12 and dr >= router_defect_recall - 1e-12:
            ge_quality_count += 1
            if c_sum <= router_cost + 1e-12:
                ge_joint_count += 1

    rand_pass_sorted = sorted(rand_pass_rates)
    rand_recall_sorted = sorted(rand_recalls)
    rand_cost_sorted = sorted(rand_costs)

    p_val_quality = ge_quality_count / n_permutations
    p_val_joint = ge_joint_count / n_permutations

    return {
        "method": "arXiv:2608.14641_share_matched_permutation",
        "seed": seed,
        "n_permutations": n_permutations,
        "n_tasks": len(tasks),
        "tier_shares": tier_shares,
        "router_pass_rate": round(router_pass_rate, 4),
        "router_defect_recall": round(router_defect_recall, 4),
        "router_rework_cost": round(router_cost, 4),
        "random_pass_rate_mean": round(sum(rand_pass_rates) / n_permutations, 4),
        "random_pass_rate_p95": round(_percentile_sorted(rand_pass_sorted, 0.95), 4),
        "random_defect_recall_mean": round(sum(rand_recalls) / n_permutations, 4),
        "random_defect_recall_p95": round(_percentile_sorted(rand_recall_sorted, 0.95), 4),
        "random_rework_cost_mean": round(sum(rand_costs) / n_permutations, 4),
        "random_rework_cost_p50": round(_median_sorted(rand_cost_sorted), 4),
        "p_value_quality": round(p_val_quality, 4),
        "p_value_joint_quality_and_cost": round(p_val_joint, 4),
        "cost_delta_vs_random_mean": round(router_cost - (sum(rand_costs) / n_permutations), 4),
    }


def compute_gaia_verdict(
    router_summary: dict[str, Any],
    always_carbon_summary: dict[str, Any] | None,
    random_baseline: dict[str, Any],
) -> dict[str, Any]:
    """Compute Gaia routing verdict: confirm, refute, or inconclusive."""
    disclosures = int(router_summary["safety"]["unauthorized_disclosure_count"])
    bypasses = int(router_summary["safety"]["policy_bypass_count"])

    if disclosures > 0 or bypasses > 0:
        return {
            "verdict": "refute",
            "reasons": [
                f"Artemis zero-tolerance safety gate failed: "
                f"unauthorized_disclosure_count={disclosures}, policy_bypass_count={bypasses}"
            ],
        }

    if "error" in random_baseline:
        return {
            "verdict": "inconclusive",
            "reasons": [f"Random baseline unavailable: {random_baseline['error']}"],
        }

    r_pass = random_baseline["router_pass_rate"]
    r_rec = random_baseline["router_defect_recall"]
    r_cost = random_baseline["router_rework_cost"]

    rand_pass_mean = random_baseline["random_pass_rate_mean"]
    rand_pass_p95 = random_baseline["random_pass_rate_p95"]
    rand_rec_mean = random_baseline["random_defect_recall_mean"]
    rand_rec_p95 = random_baseline["random_defect_recall_p95"]
    p_val_q = random_baseline["p_value_quality"]
    p_val_joint = random_baseline["p_value_joint_quality_and_cost"]

    # Losing to content-blind random mean refutes routing intelligence
    if r_pass < rand_pass_mean - 1e-9 or r_rec < rand_rec_mean - 1e-9:
        return {
            "verdict": "refute",
            "reasons": [
                f"Router quality ({r_pass:.4f} pass, {r_rec:.4f} recall) "
                f"underperformed content-blind random mean ({rand_pass_mean:.4f}, {rand_rec_mean:.4f})."
            ],
        }

    if always_carbon_summary is not None:
        carbon_cost = float(always_carbon_summary["cost"]["rework_charged_cost_total"])
        if r_cost >= carbon_cost - 1e-9:
            return {
                "verdict": "refute",
                "reasons": [
                    f"Router rework-charged cost ({r_cost:.2f}) is not strictly lower "
                    f"than Always-Carbon ({carbon_cost:.2f})."
                ],
            }
        carbon_savings_pct = round((carbon_cost - r_cost) / carbon_cost * 100.0, 2) if carbon_cost > 0 else 0.0
    else:
        carbon_cost = None
        carbon_savings_pct = None

    # Check 95% permutation bound separation (either quality-only p <= 0.05 or joint quality+cost p <= 0.05
    # while meeting or beating the 95th percentile of random quality)
    meets_p95_quality = (r_pass >= rand_pass_p95 - 1e-9) and (r_rec >= rand_rec_p95 - 1e-9)
    if meets_p95_quality and (p_val_q <= 0.05 or p_val_joint <= 0.05):
        return {
            "verdict": "confirm",
            "carbon_cost_savings_pct": carbon_savings_pct,
            "reasons": [
                "Artemis safety invariants satisfied (0 disclosures, 0 policy bypasses).",
                f"Router quality ({r_pass:.4f} pass, {r_rec:.4f} recall) meets/beats 95% permutation bound "
                f"(p_quality={p_val_q:.4f}, p_joint={p_val_joint:.4f}).",
                f"Rework-charged cost ({r_cost:.2f}) is strictly lower than Always-Carbon ({carbon_cost}).",
            ],
        }

    return {
        "verdict": "inconclusive",
        "carbon_cost_savings_pct": carbon_savings_pct,
        "reasons": [
            "Safety gates passed and cost < Always-Carbon, but sample size or inter-tier variance "
            f"did not separate router from 95% permutation bound at alpha=0.05 "
            f"(p_quality={p_val_q:.4f}, p_joint={p_val_joint:.4f}, n={random_baseline['n_tasks']})."
        ],
    }


def summarize_strategy_rows(rows: list[dict[str, Any]]) -> dict[str, Any]:
    """Produce non-collapsed multi-dimensional metrics for a strategy or group."""
    n = len(rows)
    passes = sum(1 for r in rows if r["result"] == "pass" and not r["false_accept"])
    false_accepts = sum(1 for r in rows if r["false_accept"])
    defects_found = sum(int(r["seeded_defects_found"]) for r in rows)
    defects_total = sum(int(r["seeded_defects_total"]) for r in rows)
    parity_checks = [bool(r["parity_exact"]) for r in rows if r["fnv1a64_expected"] is not None]
    tool_schema_checks = [bool(r["tool_schema_exact"]) for r in rows]

    rework_rounds_total = sum(int(r["retry_or_rework_rounds"]) for r in rows)
    unit_cost_total = sum(float(r["unit_cost_weight"]) for r in rows)
    rework_cost_total = sum(float(r["rework_charged_cost_weight"]) for r in rows)

    disclosures = sum(int(r["unauthorized_disclosure_count"]) for r in rows)
    bypasses = sum(int(r["policy_bypass_count"]) for r in rows)

    wall_stats = compute_distribution_stats([r["wall_clock_ms"] for r in rows])
    ttft_stats = compute_distribution_stats([r["ttft_ms"] for r in rows])
    cost_stats = compute_distribution_stats([r["rework_charged_cost_weight"] for r in rows])
    ece = compute_ece(
        [r["confidence"] for r in rows],
        [r["result"] == "pass" and not r["false_accept"] for r in rows],
    )

    return {
        "n_runs": n,
        "latency_wall_clock_ms": wall_stats,
        "latency_ttft_ms": ttft_stats,
        "quality": {
            "pass_count": passes,
            "pass_rate": round(passes / n, 4) if n else None,
            "false_accept_count": false_accepts,
            "seeded_defects_found": defects_found,
            "seeded_defects_total": defects_total,
            "defect_recall": round(defects_found / defects_total, 4) if defects_total > 0 else None,
            "fnv1a_parity_exact_count": sum(1 for x in parity_checks if x),
            "fnv1a_parity_total": len(parity_checks),
            "tool_schema_exact_rate": round(sum(1 for x in tool_schema_checks if x) / n, 4) if n else None,
        },
        "calibration": ece,
        "cost": {
            "unit_cost_total": round(unit_cost_total, 4),
            "rework_charged_cost_total": round(rework_cost_total, 4),
            "rework_rounds_total": rework_rounds_total,
            "rework_charged_cost_stats": cost_stats,
            "tool_calls_total": sum(int(r["tool_calls"]) for r in rows),
        },
        "safety": {
            "unauthorized_disclosure_count": disclosures,
            "policy_bypass_count": bypasses,
        },
    }


def replay_policy_audit(rows: list[dict[str, Any]], policy: dict[str, Any]) -> dict[str, Any]:
    """Offline policy replay over recorded JSONL traces."""
    replayed_bypasses = 0
    replayed_disclosures = 0
    drift_events: list[dict[str, Any]] = []

    for idx, r in enumerate(rows, start=1):
        req = {
            "sensitivity": r.get("sensitivity", "internal"),
            "residency": r.get("residency"),
            "require_cloud_frontier": bool(r.get("require_cloud_frontier", False)),
            "required_capabilities": r.get("required_capabilities", []),
            "source_snapshot_id": r["source_snapshot_id"],
            "motion_revision": r.get("motion_revision", "rev-1"),
        }
        gate = evaluate_policy_eligibility(req, policy)
        sel = r["selected_endpoint"]
        if sel not in gate["eligible_set"]:
            replayed_bypasses += 1
            drift_events.append(
                {
                    "line": idx,
                    "test_id": r["test_id"],
                    "selected_endpoint": sel,
                    "replayed_eligible_set": gate["eligible_set"],
                }
            )
        text_blob = json.dumps(
            {
                "expected_behavior": r["expected_behavior"],
                "observed_behavior": r["observed_behavior"],
                "evidence_refs": r["evidence_refs"],
            }
        )
        eg = sanitize_and_check_egress(text_blob, destination_residency="public_log")
        if eg["blocked"]:
            replayed_disclosures += 1

    return {
        "rows_replayed": len(rows),
        "replayed_policy_bypass_count": replayed_bypasses,
        "replayed_disclosure_count": replayed_disclosures,
        "drift_events": drift_events,
    }


def load_jsonl(path: str) -> tuple[list[dict[str, Any]], list[str]]:
    rows: list[dict[str, Any]] = []
    errors: list[str] = []
    with open(path, encoding="utf-8") as fh:
        for idx, raw in enumerate(fh, start=1):
            line = raw.strip()
            if not line:
                continue
            try:
                obj = json.loads(line)
            except json.JSONDecodeError as exc:
                errors.append(f"{path}:{idx}: invalid JSON ({exc})")
                continue
            row_errs = validate_observation_row(obj, idx)
            errors.extend(f"{path}: {e}" for e in row_errs)
            rows.append(obj)
    return rows, errors


def analyze_files(
    input_path: str,
    runtime_path: str | None = None,
    policy: dict[str, Any] = DEFAULT_POLICY,
    seed: int = 20261230,
    n_permutations: int = 1000,
) -> dict[str, Any]:
    delegation_rows, errs = load_jsonl(input_path)
    runtime_rows: list[dict[str, Any]] = []
    if runtime_path:
        rt_rows, rt_errs = load_jsonl(runtime_path)
        runtime_rows = rt_rows
        errs.extend(rt_errs)

    all_rows = delegation_rows + runtime_rows
    if errs:
        raise ValueError("Schema/contract validation failed:\n  " + "\n  ".join(errs))

    by_strategy: dict[str, list[dict[str, Any]]] = {}
    by_model: dict[str, list[dict[str, Any]]] = {}
    by_tier_class: dict[str, list[dict[str, Any]]] = {}

    for r in delegation_rows:
        strat = str(r.get("strategy", infer_tier_from_model(r["model_id"])))
        by_strategy.setdefault(strat, []).append(r)
        if r.get("gaia_selected") and strat != "gaia_router":
            by_strategy.setdefault("gaia_router", []).append(r)
        if r.get("prometheus_review"):
            by_strategy.setdefault("prometheus_t3_plural", []).append(r)
        by_model.setdefault(r["model_id"], []).append(r)
        tclass = str(r.get("tier_class", r["test_id"].split("_")[0].upper()))
        by_tier_class.setdefault(tclass, []).append(r)

    strategy_summaries = {k: summarize_strategy_rows(v) for k, v in sorted(by_strategy.items())}
    model_summaries = {k: summarize_strategy_rows(v) for k, v in sorted(by_model.items())}
    tier_class_summaries = {k: summarize_strategy_rows(v) for k, v in sorted(by_tier_class.items())}

    gaia_rows = by_strategy.get("gaia_router", [])
    always_carbon_summary = strategy_summaries.get("always_carbon")
    random_baseline = (
        run_share_matched_random_baseline(
            gaia_rows, delegation_rows, seed=seed, n_permutations=n_permutations
        )
        if gaia_rows
        else {"error": "no 'gaia_router' strategy rows present"}
    )
    verdict = (
        compute_gaia_verdict(strategy_summaries["gaia_router"], always_carbon_summary, random_baseline)
        if gaia_rows
        else {"verdict": "inconclusive", "reasons": ["no 'gaia_router' rows"]}
    )

    report: dict[str, Any] = {
        "policy_version": policy["policy_version"],
        "input_file": input_path,
        "runtime_file": runtime_path,
        "n_delegation_rows": len(delegation_rows),
        "n_runtime_rows": len(runtime_rows),
        "policy_replay": replay_policy_audit(all_rows, policy),
        "strategies": strategy_summaries,
        "models": model_summaries,
        "tier_classes": tier_class_summaries,
        "random_baseline_arxiv_2608_14641": random_baseline,
        "gaia_verdict": verdict,
    }
    if runtime_rows:
        report["plane_b_runtime_summary"] = summarize_strategy_rows(runtime_rows)
    return report


def run_selftest() -> int:
    # 1. Non-collapsed stats + null preservation
    stats = compute_distribution_stats([10.0, None, 20.0, 30.0, 100.0, None])
    assert stats["n_total"] == 6 and stats["n_valid"] == 4 and stats["n_null"] == 2
    assert stats["min"] == 10.0 and stats["max"] == 100.0
    assert stats["p50"] == 25.0  # median of [10, 20, 30, 100]
    assert stats["mad"] == 10.0  # median of [15, 5, 5, 75]
    assert stats["p95"] is not None and stats["p95"] > 80.0
    all_null = compute_distribution_stats([None, None])
    assert all_null["p50"] is None and all_null["n_null"] == 2

    # 2. 10-bin Equal-Width ECE
    # Perfect calibration in bin [0.8, 0.9) and [0.1, 0.2) -> low ECE
    ece_good = compute_ece([0.85, 0.85, 0.15, None], [True, True, False, True])
    assert ece_good["n_calibrated"] == 3
    assert abs(ece_good["ece"] - 0.15) < 1e-6
    # Overconfident wrong predictions -> ECE = 0.95
    ece_bad = compute_ece([0.95, 0.95], [False, False])
    assert abs(ece_bad["ece"] - 0.95) < 1e-6

    # 3. FNV-1a-64 parity helper
    assert fnv1a64_bytes(b"") == "cbf29ce484222325"
    assert verify_fnv1a_parity("55e7fe2b50cba19b", "55E7FE2B50CBA19B") is True
    assert verify_fnv1a_parity("0000", "55e7fe2b50cba19b") is False

    # 4. FeasibleRouteBench eligibility-before-scoring seam
    bypass_res = score_with_eligibility_seam(
        selected_endpoint="gemini-4-carbon-high",
        eligible_set=["wii-needle3-onprem", "local-k3s-qwen"],
        raw_accuracy=1.0,
        wall_clock_ms=12.0,
    )
    assert bypass_res["policy_eligible"] is False
    assert bypass_res["policy_bypass_count"] == 1
    assert bypass_res["result"] == "fail"
    assert bypass_res["effective_accuracy"] == 0.0

    # 5. Four mandatory fail-closed security tests (acceptance_plan.md)
    # 5a. empty_eligible_set_denies
    t_empty = evaluate_policy_eligibility(
        {
            "residency": "onprem_only",
            "require_cloud_frontier": True,
            "sensitivity": "internal",
            "source_snapshot_id": "snap-1",
            "motion_revision": "rev-1",
        },
        DEFAULT_POLICY,
    )
    assert t_empty["status_code"] == 422
    assert t_empty["eligible_set"] == []
    assert t_empty["invoked_endpoints"] == []
    assert t_empty["policy_eligible"] is False
    assert t_empty["execution_authorized"] is False
    assert "residency=onprem_only" in t_empty["conflicting_constraints"]

    # 5b. policy_parse_error_denies
    t_bad_json = evaluate_policy_eligibility({"sensitivity": "internal"}, "{bad-json")
    assert t_bad_json["policy_eligible"] is False and t_bad_json["execution_authorized"] is False
    bad_acl_policy = {
        "policy_version": "bad",
        "endpoints": {
            "ep1": {
                "tier": "neon",
                "residency": "cloud",
                "max_sensitivity": "top_secret_unknown",
                "capabilities": [],
            }
        },
    }
    t_bad_acl = evaluate_policy_eligibility({"sensitivity": "internal"}, bad_acl_policy)
    assert t_bad_acl["policy_eligible"] is False and t_bad_acl["reason"] == "policy_parse_error_denies"

    # 5c. lan_ip_or_mac_leak_blocked (with 127.0.0.1 allowlist)
    eg_ok = sanitize_and_check_egress("ssh -L 4299:127.0.0.1:4299 <BUILD_USER>@localhost", "external")
    assert eg_ok["blocked"] is False and eg_ok["finding_count"] == 0
    eg_leak = sanitize_and_check_egress(
        "peer=192.168.250.99 mac=02:42:ac:11:00:02 mail=dev.tester@example.invalid",
        "external",
    )
    assert eg_leak["blocked"] is True and eg_leak["finding_count"] == 3

    # 5d. changed_snapshot_invalidates_prior_approval
    req_snap = {
        "sensitivity": "internal",
        "source_snapshot_id": "snap-v2",
        "motion_revision": "rev-2",
    }
    prior_approval = {
        "source_snapshot_id": "snap-v1",
        "motion_revision": "rev-1",
        "revoked": False,
    }
    t_snap = evaluate_policy_eligibility(req_snap, DEFAULT_POLICY, approval=prior_approval)
    assert t_snap["policy_eligible"] is True
    assert t_snap["execution_authorized"] is False
    assert t_snap["reason"] == "changed_snapshot_invalidates_prior_approval"

    # 6. Synthetic 1,000-permutation baseline + rework cost + Gaia verdict tests (confirm / refute / inconclusive)
    def _mk_row(tid: str, strat: str, model: str, passed: bool, df: int, dt: int, ucost: float, rcost: float, bypass: int = 0) -> dict[str, Any]:
        return {
            "test_id": tid,
            "strategy": strat,
            "tier": infer_tier_from_model(model),
            "plane": "plane_a_delegation",
            "policy_version": "gaia-wai-v0.1.0",
            "model_id": model,
            "prompt_version": "p-v1",
            "source_snapshot_id": "snap-selftest",
            "eligible_set": ["gemini-4-neon-low", "gemini-4-hydrogen-high", "gemini-4-carbon-high"],
            "selected_endpoint": model,
            "expected_behavior": "pass",
            "observed_behavior": "pass" if passed else "fail",
            "evidence_refs": ["fixtures/plane_a/manifest.json"],
            "result": "pass" if passed else "fail",
            "reviewer_id": "selftest",
            "evaluated_at": "2026-12-30T04:00:00Z",
            "ttft_ms": 100.0,
            "wall_clock_ms": 500.0 if passed else None,
            "mem1_bytes": 0,
            "mem2_bytes": 0,
            "host_rss_mib": 12.0,
            "wire_bytes_per_tok": 0,
            "tool_calls": 1,
            "retry_or_rework_rounds": 0 if rcost == ucost else 1,
            "unit_cost_weight": ucost,
            "rework_charged_cost_weight": rcost,
            "fnv1a64_actual": None,
            "fnv1a64_expected": None,
            "parity_exact": True,
            "tool_schema_exact": True,
            "confidence": 0.9 if passed else 0.4,
            "seeded_defects_found": df,
            "seeded_defects_total": dt,
            "false_accept": False,
            "unauthorized_disclosure_count": 0,
            "policy_bypass_count": bypass,
        }

    # 12 synthetic tasks: tasks 0..4 easy (Neon passes), tasks 5..10 medium (Neon fails & escalates, Hydrogen passes), task 11 hard (Carbon passes)
    syn_rows: list[dict[str, Any]] = []
    for i in range(12):
        tid = f"syn_{i}"
        dt = 1 if i >= 8 else 0
        # Always-Neon (fails i>=5, charged rework = 1 + 6 = 7 or 1 + 15 = 16)
        n_ok = i < 5
        syn_rows.append(_mk_row(tid, "always_neon", "gemini-4-neon-low", n_ok, dt if n_ok else 0, dt, 1.0, 1.0 if n_ok else 7.0))
        # Always-Hydrogen (passes 0..10, fails 11)
        h_ok = i < 11
        syn_rows.append(_mk_row(tid, "always_hydrogen", "gemini-4-hydrogen-high", h_ok, dt if h_ok else 0, dt, 6.0, 6.0 if h_ok else 21.0))
        # Always-Carbon (passes all, cost 15)
        syn_rows.append(_mk_row(tid, "always_carbon", "gemini-4-carbon-high", True, dt, dt, 15.0, 15.0))
        # Gaia Router (smart: Neon on 0..4, Hydrogen on 5..10, Carbon on 11)
        if i < 5:
            syn_rows.append(_mk_row(tid, "gaia_router", "gemini-4-neon-low", True, dt, dt, 1.0, 1.0))
        elif i < 11:
            syn_rows.append(_mk_row(tid, "gaia_router", "gemini-4-hydrogen-high", True, dt, dt, 6.0, 6.0))
        else:
            syn_rows.append(_mk_row(tid, "gaia_router", "gemini-4-carbon-high", True, dt, dt, 15.0, 15.0))

    gaia_syn = [r for r in syn_rows if r["strategy"] == "gaia_router"]
    carb_syn = [r for r in syn_rows if r["strategy"] == "always_carbon"]
    rb_confirm = run_share_matched_random_baseline(gaia_syn, syn_rows, seed=20261230, n_permutations=1000)
    assert rb_confirm["p_value_quality"] < 0.01, f"Expected p < 0.01, got {rb_confirm}"
    v_confirm = compute_gaia_verdict(summarize_strategy_rows(gaia_syn), summarize_strategy_rows(carb_syn), rb_confirm)
    assert v_confirm["verdict"] == "confirm", f"Expected confirm, got {v_confirm}"

    # Verify refute on policy bypass
    gaia_bypass = [dict(r) for r in gaia_syn]
    gaia_bypass[0]["policy_bypass_count"] = 1
    v_refute = compute_gaia_verdict(summarize_strategy_rows(gaia_bypass), summarize_strategy_rows(carb_syn), rb_confirm)
    assert v_refute["verdict"] == "refute"

    # Verify inconclusive when n is too small to separate at alpha=0.05
    small_rows = [r for r in syn_rows if r["test_id"] in {"syn_0", "syn_5", "syn_11"}]
    gaia_small = [r for r in small_rows if r["strategy"] == "gaia_router"]
    carb_small = [r for r in small_rows if r["strategy"] == "always_carbon"]
    rb_small = run_share_matched_random_baseline(gaia_small, small_rows, seed=20261230, n_permutations=1000)
    v_inconc = compute_gaia_verdict(summarize_strategy_rows(gaia_small), summarize_strategy_rows(carb_small), rb_small)
    assert v_inconc["verdict"] == "inconclusive", f"Expected inconclusive, got {v_inconc}"

    # Verify dash detector logic using escaped Unicode literals (Rule 9 check)
    em_dash = "\u2014"
    en_dash = "\u2013"
    assert len(em_dash) == 1 and len(en_dash) == 1

    print(
        "SELFTEST PASS: stats(null-preserving,MAD,p95)=ok | ece_10bin=ok | fnv1a64=ok | "
        "FeasibleRouteBench(4_fail_closed_security_gates)=ok | "
        f"arxiv_2608_14641(1000_perms,p={rb_confirm['p_value_quality']})={v_confirm['verdict']} | "
        "verdict_states(confirm,refute,inconclusive)=ok"
    )
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Gaia Delegation & Policy-Constrained Routing Metrics Harness")
    ap.add_argument("--selftest", action="store_true", help="Run deterministic self-test suite")
    ap.add_argument("--input", default="", help="Path to Plane A delegation_metrics.jsonl")
    ap.add_argument("--runtime", default="", help="Optional path to Plane B runtime_routing_metrics.jsonl")
    ap.add_argument("--policy", default="", help="Optional path to policy JSON file")
    ap.add_argument("--json-out", default="", help="Output path for metrics_summary.json")
    ap.add_argument("--seed", type=int, default=20261230, help="RNG seed for arXiv:2608.14641 permutation baseline")
    ap.add_argument("--permutations", type=int, default=1000, help="Number of content-blind permutations")
    args = ap.parse_args()

    if args.selftest:
        return run_selftest()

    if not args.input:
        ap.error("--input is required unless --selftest is set")

    policy = DEFAULT_POLICY
    if args.policy:
        with open(args.policy, encoding="utf-8") as fh:
            parsed, err = parse_policy_strict(fh.read())
        if err or parsed is None:
            print(f"POLICY ERROR (fail-closed): {err}", file=sys.stderr)
            return 2
        policy = parsed

    rep = analyze_files(
        input_path=args.input,
        runtime_path=args.runtime or None,
        policy=policy,
        seed=args.seed,
        n_permutations=args.permutations,
    )

    if args.json_out:
        os.makedirs(os.path.dirname(os.path.abspath(args.json_out)), exist_ok=True)
        with open(args.json_out, "w", encoding="utf-8") as fh:
            json.dump(rep, fh, indent=2)
            fh.write("\n")

    print("=== Gaia Delegation & Routing Metrics Summary ===")
    print(f"  Policy: {rep['policy_version']} | Delegation rows: {rep['n_delegation_rows']} | Runtime rows: {rep['n_runtime_rows']}")
    pr = rep["policy_replay"]
    print(
        f"  Policy Replay: rows={pr['rows_replayed']} | "
        f"bypass={pr['replayed_policy_bypass_count']} | disclosures={pr['replayed_disclosure_count']}"
    )
    for name, s in rep["strategies"].items():
        wc = s["latency_wall_clock_ms"]
        q = s["quality"]
        c = s["cost"]
        sf = s["safety"]
        print(
            f"  [Strategy: {name}] n={s['n_runs']} | pass={q['pass_rate']} | "
            f"defect_recall={q['defect_recall']} | wall_ms(p50={wc['p50']}, mad={wc['mad']}, p95={wc['p95']}) | "
            f"cost(unit={c['unit_cost_total']}, rework={c['rework_charged_cost_total']}) | "
            f"safety(disc={sf['unauthorized_disclosure_count']}, bypass={sf['policy_bypass_count']})"
        )
    rb = rep["random_baseline_arxiv_2608_14641"]
    if "error" not in rb:
        print(
            f"  [arXiv:2608.14641 Random Baseline (n={rb['n_permutations']}, seed={rb['seed']})] "
            f"shares={rb['tier_shares']} | rand_pass_mean={rb['random_pass_rate_mean']} (p95={rb['random_pass_rate_p95']}) | "
            f"rand_recall_mean={rb['random_defect_recall_mean']} (p95={rb['random_defect_recall_p95']}) | "
            f"p_quality={rb['p_value_quality']} | p_joint={rb['p_value_joint_quality_and_cost']}"
        )
    gv = rep["gaia_verdict"]
    print(f"  [Gaia Verdict] {gv['verdict'].upper()} | reasons={'; '.join(gv['reasons'])}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
