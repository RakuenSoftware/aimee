# Aimee 1.1.9

A patch release in the `1.1` series. It fixes delegates that failed when started together, lost
files they had written, or waited a minute before doing any work.

## Upgrade

- No Compose or configuration change. Take the new images as for any patch release.
- No new database schema migrations. Stored data is kept; nothing is rewritten.
- Models with "qwen" in their name may now think before answering; see the thinking change below.

## Changes

- **Delegates can start at the same time (#3133).** Delegates launched together on a source version
  the Server had not unpacked yet collided, and all but the first failed with `cannot acquire the
  registered background source`. They now take turns.
- **Files in new directories are kept (#3133).** When a delegate wrote files into a directory it had
  created, they were silently left behind and the job still reported success. They are now copied
  back, and a file that cannot be copied fails the job.
- **Delegates start sooner (#3133).** A code search before each delegate could take a minute on a
  Server with many indexed projects. It is now much faster, and searches only the delegate's own
  project when that can be resolved.
- **Reviews keep their examples (#3133).** A review could be rejected because its example or suggested
  code is not in the reviewed file.
- **Delegates without tools answer in text (#3133).** They were told to run commands, and returned the
  command as their answer.
- **Thinking follows the endpoint, not the model name (#3133).** It was switched off for every model
  with "qwen" in its name, which could leave a delegate repeating tool calls. It is now off only for
  the `llama_native`, `llama-eval` and `ollama` providers, `.gguf` models, and agents with "llama" in
  their name.
- **Job results are no longer blank (#3133).** Answers sent through the `respond` tool are now shown.
- **Diagnose runs get more turns (#3133).** They are asked for a final answer after 24 tool turns
  instead of 12.

## Unchanged

- Compose files, synthesis images, and embedder images are the same as 1.1.8.
- Server images remain `linux/amd64` only; thin clients are built for every platform.
