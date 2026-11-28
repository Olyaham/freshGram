# freshGram migration and state contracts

These standalone tests use in-memory SQLite databases and synthetic profiles;
they never open a user's `tdata`.

```sh
cmake -S Telegram/SourceFiles/test/ayu_migration -B /tmp/fg-ayu-tests
cmake --build /tmp/fg-ayu-tests -j2
ctest --test-dir /tmp/fg-ayu-tests --output-on-failure
```

- `legacy_envelope_test.cpp` covers MIG-01..05: known encrypted columns,
  ordinary prefix-like text, unrelated columns, source-row preservation, and
  FGV-shaped migration failures.
- `state_contract_test.cpp` covers CFG-01/02 staged account loading with
  injected parse failure; HIST-01/02 restore-content and block-index
  invariants; and MIG-05 fail-closed/schema-ready gates.
- The migration executable also accepts one generated synthetic SQLite profile
  path to verify rejection before copying. Do not point it at a real profile.
