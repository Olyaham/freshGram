# Synthetic crypto migration checks

This standalone test builds the production FGV1/FGV2 vault, AYV1 reader and
transcription-secret migration with synthetic local keys and fixed legacy
fixtures. The AYV1 decoder includes the production AES-IGE decryption and
storage verification functions extracted at configure time.

Run outside the repository build tree:

```sh
cmake -S Telegram/SourceFiles/test/crypto_migrations -B /tmp/opencode/fg-crypto-migrations -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build /tmp/opencode/fg-crypto-migrations --parallel 2
ctest --test-dir /tmp/opencode/fg-crypto-migrations --output-on-failure
```
