# Aimee 1.1.8

A patch release in the `1.1` series. It fixes delegates that could not read or write files, and
corrects the Antigravity rules file written by `configure-hooks.sh`.

## Upgrade

- No Compose or configuration change. Take the new images as for any patch release.
- No new database schema migrations. Stored data is kept; nothing is rewritten.
- Re-run `configure-hooks.sh` if you use Antigravity, so its rules file is rewritten.

## Changes

- **Delegates can use files without a client session (#3130).** A plain `aimee delegate` run with no
  session had every file read and write refused with `host_action_binding_unavailable`. Such runs now
  get their own session.
- **Planned jobs run as the person who launched them (#3130).** Tasks from `aimee delegate launch`
  and job start had no identity, so their file access was refused as well. The job now keeps the
  launcher's identity and permissions, including across a server restart. The launcher's token is
  not stored. If the identity cannot be read, the tasks wait.
- **Panel summaries never use tools (#3130).** The summarising step of `aimee delegate aggregate`
  could switch tools on through its role.
- **Repeated searches are caught (#3130).** A delegate that repeats one search, changing only the
  result limit, is now warned and then stopped.
- **Antigravity rules keep their backticks (#3128).** `configure-hooks.sh` no longer runs the
  backticked text in the rules file as shell commands.

## Unchanged

- Compose files, synthesis images, and embedder images are the same as 1.1.7.
- Server images remain `linux/amd64` only; thin clients are built for every platform.
