# ZINF project context

Write all project documentation in English. Apply this rule to new documents and updates, including backlog entries and work logs, regardless of the language used in conversation.

ZINF is a C11 sector log for embedded measurement systems. The Linux CLI and Studio share the same storage core. When changing the on-disk format, verify the writer, reader, and Studio export together.

## Maintaining the work log

Read the [backlog](docs/backlog.md) at the start of every project task. Throughout the work, record every task, finding, decision, change, test result, blocker, and remaining step there. Update the existing entry for related work and open a new entry for a new topic. When closing an item, record the outcome and how it was verified. Retain closed entries for future reference.

## Project references

- Consult the [data format](docs/data-formats.md) when interpreting stored bytes. The [Python generator](tools/zinf_gen.py) produces the C configuration from [zinf.yaml](zinf.yaml).
- Follow the [developer guide](docs/developer-guide.md) to trace writes, reads, and exports and to verify each layer.
- Use the [documentation index](docs/index.md) for the public API, drivers, and embedded porting instructions.
- [MEMORY.md](MEMORY.md) records an earlier project snapshot. Track current work in the backlog.
