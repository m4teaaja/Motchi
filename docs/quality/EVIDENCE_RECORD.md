# Evidence record

Create one record per revision. Bind every result to the exact source SHA and artifact digest; a result for different bytes or scope does not qualify the claimed artifact. Use targeted checks during development and the complete applicable suite only at integration and final-artifact boundaries. Do not rerun unchanged verification. Run timing and hardware lanes on suitable hardware. Independent review and CI on the exact reviewed SHA remain required.

Use only `PASS`, `FAIL`, `BLOCKED` or `NOT_RUN` for result values, following the [test strategy](TEST_STRATEGY.md). State the environment and intended scope, and list the assertions actually checked. Record the log file path. Keep logs under the session handoff directory or that session's `out/` directory; never put logs in context.

## Template

| Field | Value |
| --- | --- |
| Session / revision | `<session> / <revision>` |
| Source SHA | `<full commit SHA>` |
| Artifact digest | `<algorithm and digest, or N/A>` |
| Environment | `<OS, hardware/profile, toolchain and relevant configuration>` |
| Assertions | `<checks and observed outcomes>` |
| Result | `PASS / FAIL / BLOCKED / NOT_RUN` |
| Log file | [log.txt](../handoffs/session/log.txt) |
