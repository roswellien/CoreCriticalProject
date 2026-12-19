# Direct API PR reviews

Issue20 connects OpenAI Responses and Mistral Chat Completions directly to PR
review using their API allowances. This path does not request, use or require
Copilot. The separate coding controller stays inactive.

Both providers review the complete PR head, normally in one request each.
For larger reviews they each receive up to three packets of whole files.
Each packet is limited to 128 KiB and sees only its part of the diff.
The PR limit stays at 100 files. Both reviews must finish before merge.

The repository caps each provider at $0.375 per PR head across all packets.
The runner divides each output allowance across that provider's requests.
OpenAI uses `gpt-5.4-2026-03-05` with 8,192 output tokens and Mistral uses
`mistral-large-4-0` with 32,768. Batched reviews require both caps and use
OpenAI's `/v1/responses/input_tokens` and a conservative Mistral byte estimate.
If either total exceeds its cap, neither provider starts inference. Check
remaining credits and disabled overages first. Estimates are not invoices.
Request timeouts are 180 seconds for OpenAI and 480 seconds for Mistral.
The entire job has 15 minutes, so a timeout can interrupt a batch.

The automatic workflow runs trusted default-branch code after exact-head successful
Bootstrap checks. It reads bounded authored patches as untrusted text. It never
checks out or executes candidate code with review secrets. Secrets exist only in
the provider review step. GitHub authority is contents/actions read and PR write;
reviews are COMMENTED, never approval, merge or branch updates.

One durable reservation covers all requests per provider. The artifact tracks
each attempt. Check every batch and both totals. Completed reservations
are reused, and pending/conflicting reservations block replay. Provider output is
strict JSON, limited to shown patch lines. Receipts retain model/request/token/cost
evidence before publication; they exclude prompts, source and credentials. An
HTTP response with valid model/usage metadata is recorded before review-content
validation, including its bounded completion status. An incomplete or malformed
review therefore retains returned usage/cost while its durable PR reservation
stays pending; it is never published as a completed review or retried silently.
An unknown outcome needs owner reconciliation, not an automatic retry or deletion
of evidence. Actual costs use conservative uncached rates; missing usage cannot
be assumed free. A stale head prevents publishing the result.

For an owner-invoked canary before default-branch activation, the existing build
workflow can call the reusable reviewer from a reviewed topic revision:

```text
gh workflow run build.yml --repo roswellien/CoreCriticalProject --ref REVIEWED_BRANCH -f review_pr=PR_NUMBER -f review_head=FULL_PR_HEAD_SHA
```

Only an owner manual dispatch can review a draft; automatic runs exclude drafts
and forks. The exact PR head must already have successful bootstrap CI. The
manual job does not mark a draft ready, run normal build jobs, approve or merge.
Automatic activation requires the reviewed workflow to land through the normal
manual PR merge path. A stored key or dispatch acknowledgment alone is not proof
of a successful review; inspect actual current-head provider receipts and results.

Run `python -B -m unittest discover -s tests -p test_api_pr_review.py -v` and the
normal repository checks. Tests use only authored real loopback HTTP fixtures.
There is no live provider call in ordinary tests. Receipt artifacts are private
repository artifacts retained for30 days; durable review markers remain on the PR.
The artifact step uses MIT-licensed GitHub
[`actions/upload-artifact` v4.6.2](https://github.com/actions/upload-artifact/tree/ea165f8d65b6e75b540449e92b4886f43607fa02),
pinned by that exact commit, to retain redacted evidence even after a failed job.

To stop new dispatches, disable Direct API PR reviews in Actions and cancel any
active review run. Preserve reservations and receipts for reconciliation. Revoke
keys only through an owner-authorized incident action. Reverting code needs a
reviewed PR and does not erase already incurred usage or posted comments.
