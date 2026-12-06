# Aimee 1.2.2

A patch release in the `1.2` series. With `v1.2.1` as the highest `v1.2.*` tag, the release
process resolves the version as 1.2.2. It upgrades 1.2.1 in place: no Compose service or
configuration changes, and no migration runs. Only the vendored memory module changes.

## Fixes

- **Large repositories are indexed (aims-db #17).**
  - **The bug:** 1.2.1 bounded each step of publishing a scan, but every publishing request still began by reading the whole staged scan, with every file's content, before its first check of the time. On a large repository that read alone outlasted the 15-second deadline, so the scan never published. The log said so: `seal of <project> failed: deadline exceeded after 15000ms`. Deleting a project read every record of a kind before it deleted any, with the same effect.
  - **The fix:** a seal now reads the staged scan in a step of its own, one bucket at a time, checking the time between buckets. Between requests the memory module keeps each file's structure, not its content. A changed file's content is read only when it is published. Retiring removed files, and deleting a project, also go one bucket at a time and resume where the previous request stopped. No request does work that grows with the repository before it first checks the time.

## Upgrade

Pull the 1.2.2 images and restart the stack. A scan left unpublished by 1.2.1 is published by the
next scan of the repository. A 1.1 installation still needs the clean install described in the
[1.2.0 notes](../v1.2.0/RELEASE_NOTES.md).
