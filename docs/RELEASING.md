# Releasing

A release happens when a human approves one. Merging to `main` proposes a version and stops when
the `release` environment requires reviewers. The latest published application release is
[1.3.0](https://github.com/RakuenSoftware/aimee/releases/tag/v1.3.0); the next patch in the
`1.3` series will propose **1.3.1**.

The automatic 0.2.196 publication exposed why a promotion merge needs a separate release decision.
It remains marked prerelease. The later **0.3.0 was an intended public release**, published on
2026-08-04. The 0.4 series ended at 0.4.6 and the 1.0 series began with 1.0.0.

## The two channels are not the same

- **`:testing` is automatic.** `publish-testing.yml` builds and publishes on every push to
  `testing`. Nobody approves it. That is what the channel is for, and nothing here changes it.
- **`main` needs approval.** `auto-release.yml` computes a version and waits.

If you want a build without a decision, use `:testing`.

## What a release run does

| Job | Waits for approval | Effect |
|-----|--------------------|--------|
| `version` | no | Infers the version. Writes it, the commit and the actor to the run summary. Nothing else. |
| `tag` | **yes** | Re-checks the version is free, then creates and pushes the tag. |
| `thin-clients` | no, but needs `tag` | Builds the CLI for Linux, macOS and Windows onto the GitHub Release. |
| `images` | no, but needs `thin-clients` | Publishes the application/container artifacts, tagged `:<version>` and `:latest`. |
| `llm-images`, `embedder-images` | no, but need `thin-clients` | Promote the tested synthesis and embedding artifacts without rebuilding their selected manifests. |
| `rollback-tag` | no | Deletes the tag and partial release when a build failed, so the version is not claimed by a release that never shipped. |

Nothing before `tag` has an effect, so rejecting leaves no tag and no artifacts. `tag` re-checks
because another release can land while a run sits in the queue.

Synthesis promotion reads `dependencies/synthesis-images.lock.json`: immutable digests,
content tags and the source commit that produced them. Both 1.1 synthesis artifacts
are the b10219 images exercised by release validation. CI verifies the source-derived
tag and its registry digest before promotion; missing or moved manifests fail closed.
The later SIGCHLD wrapper change and Dockerfile comment edits are queued for the next
upstream runtime release, as required by synthesis publication policy. Updating the
runtime or model table requires qualifying and updating this lock; a release never
rebuilds model images to fill a missing source tag.

The owner approved a bounded historical attribution exception on 2026-11-16 for
this promotion: the exact closed PR identities #3030–3037, #3042–3046 and #3051,
plus four exact Claude-authored commit identities from #3032–3035. The records in
`server-go/modules/git/attribution/check.go` pin repository, app, head, merge and
closed/merged state, or the exact commit SHA and author/committer values. Superseded
PRs stay superseded; no history is rewritten. Message/trailer checks, title/body
checks, unknown or changed identities, and API failure handling remain enforced.

## Approving one

1. Review the `testing` → `main` promotion. Its `Main merge approval` workflow builds the proposed
   version's thin clients and application images, and validates synthesis/embedder promotion sources
   with publication disabled.
2. Approve the `main-merge-approval` environment after those jobs pass, then merge to `main`.
3. Open the release run. Its summary names the version, commit and actor. Approve the separate
   `release` environment to create the tag and publish the artifacts, or reject it.

**Both gates depend on their GitHub configuration.** The branch ruleset must require deployment to
`main-merge-approval`; both environments need required reviewers. An environment with no reviewers
approves automatically. Check repository settings before treating the gates as enforced.

The separate [native-memory 0.3.3 candidate](releases/native-memory-v0.3.3/README.md) has its own
reviewed seven-wheel payload and requires nine detached signatures before creating its draft prerelease. The application workflow does not build
or publish those plugins. Publish a compatible application first, then verify a clean plugin install
from the public release assets.

## The version is inferred, except the part that is a decision

The tree declares `AIMEE_VERSION_SERIES` in `src/headers/aimee_version.h`, and that is the only
version component written down:

```c
#define AIMEE_VERSION_SERIES "1.3"
```

The patch comes from the highest `v<series>.*` tag at release time. With series `1.3` and
`v1.3.0` as the highest `v1.3.*` tag, the next proposal is `1.3.1`. When a new series opens with
no matching tag, the first proposal is `X.Y.0`. A tag in another series, such as `v1.2.2`, cannot
advance `1.3`.

**To ship a patch:** merge to `main`, approve. Nothing else.

**To move to a new series:** edit that line to the next series in a pull request, merge, approve. The first
release in a new series is `X.Y.0`. Nothing infers this, because deciding that a change set is a
minor rather than a patch is the one part of versioning a machine should not guess.

`AIMEE_VERSION` is the full string every binary reports. Release and image builds inject the resolved
version over it; the value in the header is a placeholder for local builds and is never read to
decide what to publish.

## When a release half ships

`rollback-tag` deletes the tag and partial release when `thin-clients`, `images`, `llm-images` or
`embedder-images` fails or is cancelled, so the next attempt reuses the
number instead of skipping it. It is best-effort and never masks the original failure.

This exists because it happened. On 2026-07-22 three runs failed after tagging: `v0.2.193`,
`v0.2.194` and `v0.2.195` all exist as tags with no images, and `:latest` stayed on a two week old
build while three version numbers claimed to be newer. The KB image of that vintage predates
PostgreSQL shipping inside it, so anything deploying `:latest` got a KB that could not bootstrap.

If a tag survives a failed run, delete it by hand before the next release or that version is skipped.

## The memory bundle is part of the release

The application image links and ships the vendored memory bundle under `vendor/aims-memory`
([its README](../vendor/aims-memory/README.md)). The bundle is compiled against specific public
files, recorded with their hashes in `vendor/aims-memory/bundle.json`. `make -C src lint` and the
image build both run `scripts/check_memory_bundle.py` and refuse a bundle whose recorded files
differ from the tree, naming them.

Two consequences for a release:

- A change to a recorded file cannot merge until a maintainer with access to the private memory
  repository rebuilds the bundle from the changed tree and commits it with the change.
- The server images are published for `linux/amd64` only, the platform the bundle is built for;
  the image build refuses any other target. Thin clients are still built for every platform.

## A tag is not a release

A tag may exist without a successful release. The [0.2.196 entry](https://github.com/RakuenSoftware/aimee/releases/tag/v0.2.196)
is a prerelease; [0.3.0](https://github.com/RakuenSoftware/aimee/releases/tag/v0.3.0) is an intended
public release. Published 0.4 releases continue through 0.4.6, 1.0 releases through 1.0.2,
1.1 releases through 1.1.9, 1.2 releases through 1.2.2, and 1.3 releases start at
[1.3.0](https://github.com/RakuenSoftware/aimee/releases/tag/v1.3.0).

Read the release entry, draft/prerelease flags and artifact status to establish what shipped.
Run `scripts/next-release-version.sh /tmp/aimee-next-version.txt` with freshly fetched tags to
inspect the next proposal. It writes an output file and creates no tag or release. In the current
1.3 series, with `v1.3.0` as the highest tag, it proposes 1.3.1; a later tag changes that answer.

Independent core/module repository tags and the separate native-memory plugin release do not set
the application version. See [repository extraction](core/repository-extraction.md).
