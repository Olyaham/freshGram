# freshGram migration and state contracts

These standalone tests use in-memory SQLite databases and synthetic profiles;
they never open a user's `tdata`.

```sh
cmake -S Telegram/SourceFiles/test/ayu_migration -B /tmp/fg-ayu-tests
cmake --build /tmp/fg-ayu-tests -j2
ctest --test-dir /tmp/fg-ayu-tests --output-on-failure
```

- `legacy_envelope_test.cpp` covers fail-closed detection of FGV-shaped
  values in historically sealed columns, unrelated/plaintext preservation,
  and source-row preservation.
- `state_contract_test.cpp` covers CFG-01/02 staged account loading with
  injected parse failure; HIST-01/02 restore-content and block-index
  invariants; and MIG-05 fail-closed/schema-ready gates.
- `crypto_migrations` adds end-to-end in-memory FGV1/FGV2 migration fixtures
  using the production vault, including wrong-key/context and secret-chat
  import checks. Never point either executable at a real profile.
