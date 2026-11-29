# Synthetic crypto migration checks

This standalone test builds the production FGV1/FGV2 vault, AYV1 reader,
transcription-secret migration and SQLite migration code with synthetic local
keys and fixed legacy fixtures. It verifies message-row decryption, FGV2 AAD
validation, legacy secret-chat import, and pre-copy rejection without opening
a real profile. The AYV1 decoder includes the production AES-IGE decryption
and storage verification functions extracted at configure time.

The suite also tests fail-closed SQLite metadata inspection, whole-sequence
rollback across schema/data changes with reopen checks, and encrypted-VFS
concurrency. `tools/fg-quality.sh fuzz` builds a production-linked libFuzzer
target for migration row parsing and database-copy helpers.

Run outside the repository build tree:

```sh
cmake -S Telegram/SourceFiles/test/crypto_migrations -B /tmp/opencode/fg-crypto-migrations -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build /tmp/opencode/fg-crypto-migrations --parallel 2
ctest --test-dir /tmp/opencode/fg-crypto-migrations --output-on-failure
```
