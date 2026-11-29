# FreshGram legacy format provenance

This note records the format writers found in the repository history at the
7.4.7 remediation base. It is an audit trail, not evidence that every
historical profile has been exercised through production initialization.

## FGV message and secret-chat envelopes

- `b4d63f883e5707908aa7d620021df26671f1aa31` introduced the `FGV1` secret
  vault. It derives a 32-byte key as SHA-256 of the
  `freshGram/secret-chats/vault/v1` label followed by the local MTProto key
  bytes, then uses AES-256-GCM with a 12-byte nonce and 16-byte tag. FGV1 has
  no associated data; callers' context strings are not authenticated.
- `0d501f8d67fbd08f8cc14326f59846f4af954b20` introduced `FGV2` and authenticates
  caller context as GCM associated data. The historical secret-chat writer
  uses `chat:<userId>:<chatId>`, `msg:<userId>:<chatId>:<randomId>`, and
  `file:<userId>:<chatId>:<randomId>`.
- `f1a264a06005e8515d4877734742c2fbd00a929b` added the deleted/edited message
  `SealRow` writer. Its row context is
  `ayu-row-v1:<table>:<userId>:<dialogId>:<messageId>:<field>`. Text fields
  use `ayu1:` followed by Base64 of the FGV envelope; binary fields store the
  envelope bytes directly. The writer seals the specific text/entity,
  document, reply, forward, thumbnail, media-path and MIME-type fields.
- No production `ayu2:` writer was found in the audited repository ancestry.
  A former test labelled one fixed `ayu2:` value historical without a
  verifiable source commit. It is now treated only as an unsupported,
  fail-closed input; migration does not guess its AAD or decode it.

## Whole-file AYV1 envelopes

- `f2581d5068039a0d964633b4166a0cc6a96eed53` contains the account-vault
  writer `AyuVault::WriteSealedFile`. It writes an `AYV1` prefix followed by
  Telegram's local encrypted-descriptor payload (`PrepareEncrypted`), using
  the local MTProto auth key. The account file is
  `tdata/ayu_accounts.enc`; its plaintext is the selected account-scoped
  settings JSON.
- The whole-database snapshot writer uses the same AYV1 container around a
  serialized SQLite image. The image can itself contain FGV1/FGV2 rows; the
  outer file is AYV1, not FGV. Commit
  `6ba6ac7925d4d526ff4232c33e2b7832daa3cb46` renamed the stored paths to the
  `fresh*` names. The current path migration maps `ayudata.enc` to
  `freshdata.enc` and `ayu_accounts.enc` to `fresh_accounts.enc`.

## What remains unproven

The standalone crypto/migration suite links production format readers,
writers, SQLite copy/migration code and synthetic keys. Its runtime-created
FGV2 rows establish the audited contexts, but they are not fixed byte-for-byte
artifacts emitted by the historical `SealRow` caller.

The opt-in Debug test-agent startup fixture separately exercises production
initialization with synthetic data: it attaches an AYV1 account vault through
the real `Storage::Domain` startup path, checks settings readback, stages a
historical v4 whole-database snapshot before `AyuDatabase::initialize()`, and
reads the imported message back from the current database while retaining the
source snapshot. This closes FG-P0-001 for those fixtures; it does not prove
arbitrary real-world profiles or byte-for-byte historical `SealRow` output.

FGV1's lack of AAD and mixed plaintext/sealed rows make arbitrary corruption
undetectable from magic bytes alone. A recognized full-size `ayu1:` candidate
is authenticated before migration; malformed or unauthenticated candidates
fail before source mutation. Short prefix-like user text remains ambiguous.
No claim is made that arbitrary damaged ciphertext or every mixed-format
profile can be identified.
