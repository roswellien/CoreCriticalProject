"""Wrangler build gate: validate the staged asset promotion against the live signed catalog."""
from __future__ import annotations

import datetime as dt
import sys
from pathlib import Path

import release_retention as policy
from reconcile_playtest import LIVE_URLS, bounded_https


MAX_ASSET_LIFETIME = dt.timedelta(days=7)
MAX_ISSUE_AGE = dt.timedelta(days=1)


def validate_candidate(candidate: bytes, live: bytes, now: dt.datetime,
                       trust: Path = policy.TRUST, verifier: Path = policy.VERIFIER) -> None:
    previous = policy.verified_payload(live, trust, verifier)
    proposed = policy.verified_payload(candidate, trust, verifier)
    current = policy.catalog_from_payload("asset", previous, {}, now, False)
    fresh = policy.catalog_from_payload("asset", proposed, {}, now, True)
    policy.require(all(item.family[0] == "pack" for cat in (current, fresh)
                       for item in cat.artifacts), "Expected signed asset catalogs")
    # An unchanged legacy envelope is still supported until its original expiry.
    if candidate == live:
        return
    issued = policy.timestamp(proposed["issued_utc"])
    policy.require(fresh.sequence > current.sequence and
                   issued >= policy.timestamp(previous["issued_utc"]) and
                   issued >= now - MAX_ISSUE_AGE,
                   "New asset catalog must have a fresh issue time and higher sequence")
    policy.require(fresh.expires - issued <= MAX_ASSET_LIFETIME,
                   "New asset catalog validity must not exceed seven days")


def main() -> int:
    try:
        candidate = Path("assets/channels/playtest/catalog.json").read_bytes()
        # Deployment stages copy these exact repository trust artifacts beside the gate.
        root = Path(__file__).resolve().parent
        staged_trust = root / "update-trust.json"
        staged_verifier = root / "verify_discord_release_catalog.ps1"
        if staged_trust.is_file() and staged_verifier.is_file():
            trust, verifier = staged_trust, staged_verifier
        else:
            trust, verifier = policy.TRUST, policy.VERIFIER
        validate_candidate(candidate, bounded_https(LIVE_URLS["asset"]),
                           dt.datetime.now(dt.timezone.utc), trust, verifier)
        print("Asset catalog promotion verified")
        return 0
    except Exception as exc:
        message = str(exc) if isinstance(exc, policy.RetentionError) else type(exc).__name__
        print(f"Asset catalog promotion blocked: {message}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
