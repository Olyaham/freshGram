#!/usr/bin/env python3
"""Synthetic freshGram v3 profile fixtures.

This tool never reads a real tdata directory. It builds a deterministic
SQLite schema-v3 database, seals it in every legacy container that the
downstream branch understands (FGV1, FGV2, AYV1, plain), builds an upstream
AYV2 backup, and seals representative column values with the exact
downstream row AAD contexts.

The byte layouts are taken from:

  downstream Telegram/SourceFiles/ayu/secret/secret_vault.cpp
  downstream Telegram/SourceFiles/ayu/data/ayu_archive.h
  downstream Telegram/SourceFiles/ayu/data/ayu_encryption.h
  downstream Telegram/SourceFiles/ayu/data/ayu_vault.cpp
  downstream Telegram/SourceFiles/storage/details/storage_file_utilities.cpp
  downstream Telegram/SourceFiles/mtproto/mtproto_auth_key.cpp
  upstream   Telegram/SourceFiles/ayu/data/fresh_vault.cpp

Usage:
    freshgram_fixtures.py generate [--out DIR]
    freshgram_fixtures.py verify   [--out DIR]
    freshgram_fixtures.py show     [--out DIR]
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
import shutil
import sqlite3
import struct
import sys
import tempfile
from pathlib import Path

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes
from cryptography.hazmat.primitives.ciphers.aead import AESGCM

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_OUT = ROOT / "fixtures"

MAGIC_FGV1 = b"FGV1"
MAGIC_FGV2 = b"FGV2"
MAGIC_AYV1 = b"AYV1"
MAGIC_AYV2 = b"AYV2"
VAULT_LABEL = b"freshGram/secret-chats/vault/v1"
NONCE_SIZE = 12
TAG_SIZE = 16
HEADER_SIZE = 4 + NONCE_SIZE + TAG_SIZE

SNAPSHOT_CONTEXT = "ayu-snapshot-v1"
BACKUP_NAME = "ayudata_backup_1700000000.enc"
BACKUP_CONTEXT = "ayu-backup-v1:" + BACKUP_NAME

LOCAL_KEY_SEED = b"freshGram synthetic fixture localKey v1; not a real key"
AUTH_KEY = hashlib.sha256(LOCAL_KEY_SEED).digest() * 8  # 256 bytes
assert len(AUTH_KEY) == 256


# ---------------------------------------------------------------------------
# FGV1/FGV2: AES-256-GCM, key = SHA256(label || localKey), nonce 12, tag 16.
# FGV2 authenticates the context as AAD, FGV1 ignores it (legacy).
# ---------------------------------------------------------------------------

def vault_key(local_key: bytes = AUTH_KEY) -> bytes:
    return hashlib.sha256(VAULT_LABEL + local_key).digest()


def _nonce(label: str, length: int = NONCE_SIZE) -> bytes:
    return hashlib.sha256(b"fixture-nonce:" + label.encode()).digest()[:length]


def _padding(label: str, size: int) -> bytes:
    out = b""
    counter = 0
    while len(out) < size:
        out += hashlib.sha256(
            b"fixture-padding:" + label.encode() + struct.pack(">I", counter)
        ).digest()
        counter += 1
    return out[:size]


def fgv_seal(plain: bytes, context: str, *, bound: bool = True,
             magic: bytes = MAGIC_FGV2, nonce: bytes | None = None,
             key: bytes | None = None) -> bytes:
    key = key or vault_key()
    nonce = nonce or _nonce(f"{magic.decode()}:{context}:{hashlib.sha256(plain).hexdigest()}")
    aad = context.encode() if bound else None
    sealed = AESGCM(key).encrypt(nonce, plain, aad)
    # Downstream layout: magic | nonce | tag | ciphertext.
    return magic + nonce + sealed[-TAG_SIZE:] + sealed[:-TAG_SIZE]


def fgv_open(blob: bytes, context: str, key: bytes | None = None) -> bytes:
    key = key or vault_key()
    if blob[:4] == MAGIC_FGV1:
        bound = False
    elif blob[:4] == MAGIC_FGV2:
        bound = True
    else:
        raise ValueError("not an FGV envelope")
    if len(blob) < HEADER_SIZE:
        raise ValueError("truncated FGV header")
    nonce = blob[4:4 + NONCE_SIZE]
    tag = blob[4 + NONCE_SIZE:HEADER_SIZE]
    ciphertext = blob[HEADER_SIZE:]
    return AESGCM(key).decrypt(
        nonce, ciphertext + tag, context.encode() if bound else None)


# ---------------------------------------------------------------------------
# Telegram local-key AES-IGE used by AYV1/AYV2 and by the TDesktop file writer.
# ---------------------------------------------------------------------------

def _ecb(key: bytes, encrypt: bool):
    mode = modes.ECB()
    cipher = Cipher(algorithms.AES(key), mode)
    return cipher.encryptor() if encrypt else cipher.decryptor()


def ige_encrypt(data: bytes, key: bytes, iv: bytes) -> bytes:
    if len(data) % 16 or len(iv) != 32:
        raise ValueError("IGE needs 16-byte blocks and a 32-byte IV")
    c_prev, p_prev = iv[:16], iv[16:]
    out = bytearray()
    for i in range(0, len(data), 16):
        block = bytes(a ^ b for a, b in zip(data[i:i + 16], c_prev))
        encrypted = _ecb(key, True).update(block)
        out += bytes(a ^ b for a, b in zip(encrypted, p_prev))
        c_prev, p_prev = out[-16:], data[i:i + 16]
    return bytes(out)


def ige_decrypt(data: bytes, key: bytes, iv: bytes) -> bytes:
    if len(data) % 16 or len(iv) != 32:
        raise ValueError("IGE needs 16-byte blocks and a 32-byte IV")
    c_prev, p_prev = iv[:16], iv[16:]
    out = bytearray()
    for i in range(0, len(data), 16):
        block = bytes(a ^ b for a, b in zip(data[i:i + 16], p_prev))
        decrypted = _ecb(key, False).update(block)
        out += bytes(a ^ b for a, b in zip(decrypted, c_prev))
        c_prev, p_prev = data[i:i + 16], out[-16:]
    return bytes(out)


def prepare_aes_oldmtp(key128: bytes, auth_key: bytes = AUTH_KEY):
    """Mirror AuthKey::prepareAES_oldmtp with send=false (x = 8)."""
    x = 8
    sha = lambda data: hashlib.sha1(data).digest()  # noqa: E731
    sha_a = sha(key128 + auth_key[0 + x:32 + x])
    sha_b = sha(auth_key[32 + x:48 + x] + key128 + auth_key[48 + x:64 + x])
    sha_c = sha(auth_key[64 + x:96 + x] + key128)
    sha_d = sha(key128 + auth_key[96 + x:128 + x])
    aes_key = sha_a[0:8] + sha_b[8:20] + sha_c[4:16]
    aes_iv = sha_a[8:20] + sha_b[0:8] + sha_c[16:20] + sha_d[0:8]
    return aes_key, aes_iv


def q_serialize(data: bytes) -> bytes:
    return struct.pack(">I", len(data)) + data


def ayv1_seal(plain: bytes, auth_key: bytes = AUTH_KEY) -> bytes:
    serialized = q_serialize(plain)
    raw = struct.pack("<I", len(serialized)) + serialized
    original = len(raw)
    padded = raw + _padding("ayv1", (-len(raw)) % 16)
    raw = bytearray(padded)
    struct.pack_into("<I", raw, 0, original)
    checksum = hashlib.sha1(raw).digest()[:16]
    aes_key, aes_iv = prepare_aes_oldmtp(checksum, auth_key)
    return MAGIC_AYV1 + checksum + ige_encrypt(bytes(raw), aes_key, aes_iv)


def ayv1_open(blob: bytes, auth_key: bytes = AUTH_KEY) -> bytes:
    if blob[:4] != MAGIC_AYV1:
        raise ValueError("not an AYV1 envelope")
    encrypted = blob[4:]
    if len(encrypted) <= 16 or len(encrypted) % 16:
        raise ValueError("bad AYV1 size")
    checksum, ciphertext = encrypted[:16], encrypted[16:]
    aes_key, aes_iv = prepare_aes_oldmtp(checksum, auth_key)
    plain = ige_decrypt(ciphertext, aes_key, aes_iv)
    if hashlib.sha1(plain).digest()[:16] != checksum:
        raise ValueError("bad AYV1 checksum")
    size = struct.unpack_from("<I", plain, 0)[0]
    if size < 8 or size > len(plain):
        raise ValueError("bad AYV1 payload size")
    length = struct.unpack_from(">I", plain, 4)[0]
    if 8 + length > size:
        raise ValueError("bad AYV1 QByteArray length")
    return plain[8:8 + length]


def ayv2_seal(plain: bytes, auth_key: bytes = AUTH_KEY) -> bytes:
    out = bytearray(MAGIC_AYV2)
    block = 1 << 20
    for offset in range(0, len(plain), block):
        chunk = plain[offset:offset + block]
        packed = struct.pack(">I", len(chunk)) + __import__("zlib").compress(chunk, 3)
        sealed = ayv1_seal(packed, auth_key)
        out += struct.pack(">I", len(sealed)) + sealed
    out += struct.pack(">I", 0)
    out += struct.pack(">Q", len(plain))
    return bytes(out)


def ayv2_open(blob: bytes, auth_key: bytes = AUTH_KEY) -> bytes:
    if blob[:4] != MAGIC_AYV2:
        raise ValueError("not an AYV2 envelope")
    pos = 4
    plain = bytearray()
    while True:
        length = struct.unpack_from(">I", blob, pos)[0]
        pos += 4
        if not length:
            break
        sealed = blob[pos:pos + length]
        pos += length
        packed = ayv1_open(sealed, auth_key)
        expected = struct.unpack_from(">I", packed, 0)[0]
        import zlib
        chunk = zlib.decompress(packed[4:])
        if len(chunk) != expected:
            raise ValueError("AYV2 block size mismatch")
        plain += chunk
    expected = struct.unpack_from(">Q", blob, pos)[0]
    pos += 8
    if pos != len(blob) or len(plain) != expected:
        raise ValueError("AYV2 trailing data mismatch")
    return bytes(plain)


# ---------------------------------------------------------------------------
# Schema v3 (downstream) and a synthetic canonical dataset.
# ---------------------------------------------------------------------------

MESSAGE_COLUMNS = [
    "fakeId", "userId", "dialogId", "groupedId", "peerId", "fromId",
    "topicId", "messageId", "date", "flags", "editDate", "views",
    "fwdFlags", "fwdFromId", "fwdName", "fwdDate", "fwdPostAuthor",
    "postAuthor", "replyFlags", "replyMessageId", "replyPeerId",
    "replyTopId", "replyForumTopic", "replySerialized",
    "replyMarkupSerialized", "entityCreateDate", "text", "textEntities",
    "mediaPath", "hqThumbPath", "documentType", "documentSerialized",
    "thumbsSerialized", "documentAttributesSerialized", "mimeType",
]

TABLES: dict[str, list[tuple[str, str, str]]] = {
    "SchemaVersion": [
        ("id", "INTEGER", "pk"),
        ("version", "INTEGER", ""),
    ],
    "DeletedMessage": [(c, "BLOB" if c in {
        "replySerialized", "replyMarkupSerialized", "textEntities",
        "documentSerialized", "thumbsSerialized",
        "documentAttributesSerialized"} else "TEXT" if c in {
        "fwdName", "fwdPostAuthor", "postAuthor", "text", "mediaPath",
        "hqThumbPath", "mimeType"} else "INTEGER", "pk" if c == "fakeId" else "")
        for c in MESSAGE_COLUMNS],
    "EditedMessage": [(c, "BLOB" if c in {
        "replySerialized", "replyMarkupSerialized", "textEntities",
        "documentSerialized", "thumbsSerialized",
        "documentAttributesSerialized"} else "TEXT" if c in {
        "fwdName", "fwdPostAuthor", "postAuthor", "text", "mediaPath",
        "hqThumbPath", "mimeType"} else "INTEGER", "pk" if c == "fakeId" else "")
        for c in MESSAGE_COLUMNS],
    "DeletedDialog": [
        ("fakeId", "INTEGER", "pk"), ("userId", "INTEGER", ""),
        ("dialogId", "INTEGER", ""), ("peerId", "INTEGER", ""),
        ("folderId", "INTEGER", ""), ("topMessage", "INTEGER", ""),
        ("lastMessageDate", "INTEGER", ""), ("flags", "INTEGER", ""),
        ("entityCreateDate", "INTEGER", ""),
    ],
    "KeptDialog": [
        ("fakeId", "INTEGER", "pk"), ("userId", "INTEGER", ""),
        ("dialogId", "INTEGER", ""), ("kind", "INTEGER", ""),
        ("title", "TEXT", ""), ("username", "TEXT", ""),
        ("accessHash", "INTEGER", ""), ("folderId", "INTEGER", ""),
        ("lastMessageDate", "INTEGER", ""), ("lost", "INTEGER", ""),
    ],
    "KeptTopic": [
        ("fakeId", "INTEGER", "pk"), ("userId", "INTEGER", ""),
        ("dialogId", "INTEGER", ""), ("rootId", "INTEGER", ""),
        ("title", "TEXT", ""), ("colorId", "INTEGER", ""),
        ("iconId", "INTEGER", ""), ("creatorId", "INTEGER", ""),
        ("date", "INTEGER", ""), ("flags", "INTEGER", ""),
    ],
    "DeletedMarkup": [
        ("fakeId", "INTEGER", "pk"), ("userId", "INTEGER", ""),
        ("dialogId", "INTEGER", ""), ("messageId", "INTEGER", ""),
        ("markup", "BLOB", ""), ("entityCreateDate", "INTEGER", ""),
    ],
    "DeletedExtra": [
        ("fakeId", "INTEGER", "pk"), ("userId", "INTEGER", ""),
        ("dialogId", "INTEGER", ""), ("messageId", "INTEGER", ""),
        ("reactions", "BLOB", ""), ("repliesCount", "INTEGER", ""),
        ("commentsChannelId", "INTEGER", ""), ("commentsRootId", "INTEGER", ""),
        ("commentsReadTill", "INTEGER", ""), ("commentsMaxId", "INTEGER", ""),
        ("repliers", "TEXT", ""), ("entityCreateDate", "INTEGER", ""),
    ],
    "LocalPin": [
        ("fakeId", "INTEGER", "pk"), ("userId", "INTEGER", ""),
        ("peerId", "INTEGER", ""), ("position", "INTEGER", ""),
    ],
    "KnownUser": [
        ("fakeId", "INTEGER", "pk"), ("userId", "INTEGER", ""),
        ("peerId", "INTEGER", ""), ("accessHash", "INTEGER", ""),
        ("firstName", "TEXT", ""), ("lastName", "TEXT", ""),
        ("username", "TEXT", ""), ("updatedAt", "INTEGER", ""),
    ],
    "SecretChat": [
        ("fakeId", "INTEGER", "pk"), ("userId", "INTEGER", ""),
        ("chatId", "INTEGER", ""), ("accessHash", "INTEGER", ""),
        ("peerUserId", "INTEGER", ""), ("creator", "INTEGER", ""),
        ("state", "INTEGER", ""), ("keyData", "BLOB", ""),
        ("fingerprint", "INTEGER", ""), ("myIn", "INTEGER", ""),
        ("myOut", "INTEGER", ""), ("hisIn", "INTEGER", ""),
        ("hisLayer", "INTEGER", ""), ("date", "INTEGER", ""),
        ("lastDate", "INTEGER", ""), ("unread", "INTEGER", ""),
    ],
    "SecretMessage": [
        ("fakeId", "INTEGER", "pk"), ("userId", "INTEGER", ""),
        ("chatId", "INTEGER", ""), ("randomId", "INTEGER", ""),
        ("outgoing", "INTEGER", ""), ("date", "INTEGER", ""),
        ("kind", "INTEGER", ""), ("seqIn", "INTEGER", ""),
        ("seqOut", "INTEGER", ""), ("text", "TEXT", ""),
        ("payload", "BLOB", ""),
    ],
    "PeekedStatus": [
        ("fakeId", "INTEGER", "pk"), ("userId", "INTEGER", ""),
        ("targetId", "INTEGER", ""), ("kind", "INTEGER", ""),
        ("time", "INTEGER", ""), ("checkedAt", "INTEGER", ""),
    ],
    "PeekRestore": [
        ("fakeId", "INTEGER", "pk"), ("userId", "INTEGER", ""),
        ("option", "INTEGER", ""), ("flags", "INTEGER", ""),
        ("always", "TEXT", ""), ("never", "TEXT", ""),
    ],
    "SecretState": [
        ("fakeId", "INTEGER", "pk"), ("userId", "INTEGER", ""),
        ("qts", "INTEGER", ""), ("date", "INTEGER", ""),
    ],
    "RegexFilter": [
        ("id", "BLOB", "pk"), ("text", "TEXT", ""),
        ("enabled", "INTEGER", ""), ("reversed", "INTEGER", ""),
        ("caseInsensitive", "INTEGER", ""), ("dialogId", "INTEGER", ""),
    ],
    "RegexFilterGlobalExclusion": [
        ("fakeId", "INTEGER", "pk"), ("dialogId", "INTEGER", ""),
        ("filterId", "BLOB", ""),
    ],
    "SpyMessageRead": [
        ("fakeId", "INTEGER", "pk"), ("userId", "INTEGER", ""),
        ("dialogId", "INTEGER", ""), ("messageId", "INTEGER", ""),
        ("entityCreateDate", "INTEGER", ""),
    ],
    "SpyMessageContentsRead": [
        ("fakeId", "INTEGER", "pk"), ("userId", "INTEGER", ""),
        ("dialogId", "INTEGER", ""), ("messageId", "INTEGER", ""),
        ("entityCreateDate", "INTEGER", ""),
    ],
}

INDEXES = [
    ("idx_deleted_message_userId_dialogId_topicId_messageId", "DeletedMessage",
     ["userId", "dialogId", "topicId", "messageId"]),
    ("idx_deleted_message_userId_dialogId_messageId", "DeletedMessage",
     ["userId", "dialogId", "messageId"]),
    ("idx_edited_message_userId_dialogId_messageId", "EditedMessage",
     ["userId", "dialogId", "messageId"]),
    ("idx_known_user_userId_peerId", "KnownUser", ["userId", "peerId"]),
    ("idx_secret_chat_userId_chatId", "SecretChat", ["userId", "chatId"]),
    ("idx_secret_message_userId_chatId_randomId", "SecretMessage",
     ["userId", "chatId", "randomId"]),
]

TIME = 1760000000


def row_message(fake_id: int, user: int, dialog: int, message: int,
                text: str, **kwargs):
    row = {c: 0 for c, _, _ in TABLES["DeletedMessage"]}
    row.update({
        "fakeId": fake_id, "userId": user, "dialogId": dialog,
        "peerId": abs(dialog), "messageId": message, "date": TIME + message,
        "entityCreateDate": TIME + message, "text": text,
        "textEntities": b"", "documentType": 0,
        "replySerialized": b"", "replyMarkupSerialized": b"",
        "documentSerialized": b"", "thumbsSerialized": b"",
        "documentAttributesSerialized": b"",
        "fwdName": "", "fwdPostAuthor": "", "postAuthor": "",
        "mediaPath": "", "hqThumbPath": "", "mimeType": "",
    })
    row.update(kwargs)
    return row


def build_dataset():
    """Return (tables, envelopes, secrets).

    ``tables[table]`` contains plaintext rows (bytes for BLOB columns).
    ``envelopes[table][pk]`` maps a column to ('text'|'blob', context).
    """
    user_a, user_b = 1001, 1002
    dialog_channel, dialog_user = -1001234567890, 2002
    tables: dict[str, list[dict]] = {name: [] for name in TABLES}
    envelopes: dict[str, dict[str, dict[str, tuple[str, str]]]] = {
        name: {} for name in TABLES
    }
    secrets: dict[str, dict] = {}

    tables["SchemaVersion"].append({"id": 1, "version": 3})

    # DeletedMessage 1: pure legacy plaintext row.
    tables["DeletedMessage"].append(row_message(
        1, user_a, dialog_channel, 101, "legacy plaintext",
        fwdName="plain fwd", mediaPath="tdata/media/a/1.jpg",
        textEntities=b"plain-entities", mimeType="image/jpeg",
    ))

    # DeletedMessage 2: current ayu2 text + FGV2 blobs + sealed media paths.
    row = row_message(
        2, user_a, dialog_channel, 102, "sealed ayu2 text",
        fwdName="sealed fwd", fwdPostAuthor="sealed post author",
        postAuthor="sealed channel author",
        mediaPath="tdata/ayu_media/a/2.jpg",
        hqThumbPath="tdata/ayu_media/a/2.hq.jpg",
        mimeType="image/jpeg",
        textEntities=b"sealed-entities", documentSerialized=b"sealed-doc",
        replySerialized=b"sealed-reply", replyMarkupSerialized=b"sealed-markup",
        thumbsSerialized=b"sealed-thumbs",
        documentAttributesSerialized=b"sealed-attrs",
    )
    tables["DeletedMessage"].append(row)
    envelopes["DeletedMessage"]["2"] = {
        "text": ("text", "ayu2"),
        "fwdName": ("text", "ayu2"),
        "fwdPostAuthor": ("text", "ayu2"),
        "postAuthor": ("text", "ayu2"),
        "mediaPath": ("text", "ayu2"),
        "hqThumbPath": ("text", "ayu2"),
        "mimeType": ("text", "ayu2"),
        "textEntities": ("blob", "fgv2"),
        "documentSerialized": ("blob", "fgv2"),
        "replySerialized": ("blob", "fgv2"),
        "replyMarkupSerialized": ("blob", "fgv2"),
        "thumbsSerialized": ("blob", "fgv2"),
        "documentAttributesSerialized": ("blob", "fgv2"),
    }

    # DeletedMessage 3: legacy ayu1 prefix + one unbound FGV1 blob.
    row = row_message(
        3, user_b, dialog_user, 103, "sealed with legacy ayu1 prefix",
        textEntities=b"legacy fgv1 entities",
        mediaPath="tdata/ayu_media/b/3.jpg",
    )
    tables["DeletedMessage"].append(row)
    envelopes["DeletedMessage"]["3"] = {
        "text": ("text", "ayu1"),
        "textEntities": ("blob", "fgv1"),
        "mediaPath": ("text", "ayu1"),
    }

    # DeletedMessage 4: literal prefix collision must survive as plaintext.
    row = row_message(
        4, user_b, dialog_user, 104, "ayu1:literal-not-base64",
        textEntities=b"ayu2:also-not-an-envelope",
    )
    tables["DeletedMessage"].append(row)

    # EditedMessage: two revisions, both sealed.
    for fake_id, revision, dialog, message, text in [
        (10, 1, dialog_channel, 201, "edited revision one"),
        (11, 2, dialog_channel, 201, "edited revision two"),
        (12, 1, dialog_user, 202, "edited private message"),
    ]:
        row = row_message(fake_id, user_a, dialog, message, text,
                          editDate=TIME + 100 + revision)
        row["editDate"] = TIME + 100 + revision
        row["entityCreateDate"] = TIME + message
        tables["EditedMessage"].append(row)
        envelopes["EditedMessage"][str(fake_id)] = {
            "text": ("text", "ayu2"),
        }

    # DeletedExtra / DeletedMarkup: reactions, comments, inline buttons.
    tables["DeletedExtra"].append({
        "fakeId": 20, "userId": user_a, "dialogId": dialog_channel,
        "messageId": 102, "reactions": b"synthetic reactions",
        "repliesCount": 7, "commentsChannelId": -1001234567890,
        "commentsRootId": 900, "commentsReadTill": 5, "commentsMaxId": 12,
        "repliers": "1001,1002", "entityCreateDate": TIME + 300,
    })
    envelopes["DeletedExtra"]["20"] = {
        "reactions": ("blob", "fgv2"),
        "repliers": ("text", "ayu2"),
    }
    tables["DeletedMarkup"].append({
        "fakeId": 21, "userId": user_a, "dialogId": dialog_channel,
        "messageId": 102, "markup": b"synthetic inline markup",
        "entityCreateDate": TIME + 301,
    })
    envelopes["DeletedMarkup"]["21"] = {"markup": ("blob", "fgv2")}

    tables["KeptDialog"].append({
        "fakeId": 30, "userId": user_a, "dialogId": dialog_channel,
        "kind": 2, "title": "Kept channel title", "username": "kept_channel",
        "accessHash": 123456789012345, "folderId": 3,
        "lastMessageDate": TIME + 400, "lost": 1,
    })
    envelopes["KeptDialog"]["30"] = {
        "title": ("text", "ayu2"),
        "username": ("text", "ayu2"),
    }
    tables["KeptTopic"].append({
        "fakeId": 31, "userId": user_a, "dialogId": dialog_channel,
        "rootId": 777, "title": "Kept topic title", "colorId": 4,
        "iconId": 5, "creatorId": user_a, "date": TIME + 401, "flags": 0,
    })
    envelopes["KeptTopic"]["31"] = {"title": ("text", "ayu2")}

    tables["KnownUser"].append({
        "fakeId": 40, "userId": user_a, "peerId": user_b,
        "accessHash": 987654321098765, "firstName": "Synthetic",
        "lastName": "Person", "username": "synthetic_person",
        "updatedAt": TIME + 500,
    })
    envelopes["KnownUser"]["40"] = {
        "firstName": ("text", "ayu2"),
        "lastName": ("text", "ayu2"),
        "username": ("text", "ayu2"),
    }

    filter_id = b"filter-current"
    tables["RegexFilter"].append({
        "id": filter_id, "text": "secret.*regex", "enabled": 1,
        "reversed": 0, "caseInsensitive": 1, "dialogId": dialog_channel,
    })
    envelopes["RegexFilter"]["filter-current"] = {"text": ("text", "ayu2")}
    tables["RegexFilter"].append({
        "id": b"filter-legacy", "text": "legacy regex", "enabled": 1,
        "reversed": 1, "caseInsensitive": 0, "dialogId": None,
    })
    envelopes["RegexFilter"]["filter-legacy"] = {"text": ("text", "regex-legacy")}
    tables["RegexFilterGlobalExclusion"].append({
        "fakeId": 50, "dialogId": dialog_channel, "filterId": filter_id,
    })

    # Secret chat rows: the whole payload is bound with chat:/msg: contexts
    # and the scalar columns are zeroed by downstream before storing.
    chat_payload_plain = {
        "accessHash": 555000111222333, "peerUserId": user_b, "creator": 1,
        "state": 2, "fingerprint": 0x1122334455667788,
        "myIn": 0, "myOut": 0, "hisIn": 0, "hisLayer": 1,
        "date": TIME + 600, "lastDate": TIME + 601, "unread": 0,
        "keyData": b"secret-chat-key-material",
        "chatId": 9001,
    }
    tables["SecretChat"].append({
        "fakeId": 60, "userId": user_a, "chatId": 9001,
        "accessHash": 0, "peerUserId": 0, "creator": 0, "state": 0,
        "keyData": b"", "fingerprint": 0, "myIn": 0, "myOut": 0,
        "hisIn": 0, "hisLayer": 0, "date": 0, "lastDate": 0, "unread": 0,
    })
    secrets["SecretChat:60"] = chat_payload_plain

    msg_payload_plain = {
        "chatId": 9001, "randomId": 0x1234567890ABCDEF,
        "outgoing": 1, "date": TIME + 602, "kind": 0,
        "seqIn": 1, "seqOut": 2, "meta": b"", "text": "secret hello",
    }
    tables["SecretMessage"].append({
        "fakeId": 61, "userId": user_a, "chatId": 9001,
        "randomId": 0x1234567890ABCDEF, "outgoing": 0, "date": 0,
        "kind": 0, "seqIn": 0, "seqOut": 0, "text": "", "payload": b"",
    })
    secrets["SecretMessage:61"] = msg_payload_plain

    # Remaining metadata tables.
    tables["DeletedDialog"].append({
        "fakeId": 70, "userId": user_a, "dialogId": dialog_channel,
        "peerId": abs(dialog_channel), "folderId": 1,
        "topMessage": 500, "lastMessageDate": TIME + 700, "flags": 3,
        "entityCreateDate": TIME + 700,
    })
    tables["LocalPin"].append({
        "fakeId": 80, "userId": user_a, "peerId": dialog_channel,
        "position": 0,
    })
    tables["PeekedStatus"].append({
        "fakeId": 90, "userId": user_a, "targetId": user_b,
        "kind": 1, "time": TIME + 800, "checkedAt": TIME + 801,
    })
    tables["PeekRestore"].append({
        "fakeId": 91, "userId": user_a, "option": 1, "flags": 0,
        "always": "1002", "never": "1003",
    })
    tables["SecretState"].append({
        "fakeId": 92, "userId": user_a, "qts": 100, "date": TIME + 802,
    })
    tables["SpyMessageRead"].append({
        "fakeId": 95, "userId": user_a, "dialogId": dialog_channel,
        "messageId": 101, "entityCreateDate": TIME + 803,
    })
    tables["SpyMessageContentsRead"].append({
        "fakeId": 96, "userId": user_a, "dialogId": dialog_channel,
        "messageId": 101, "entityCreateDate": TIME + 804,
    })

    return tables, envelopes, secrets


# ---------------------------------------------------------------------------
# Envelope application and canonical hashing.
# ---------------------------------------------------------------------------

def row_context(table: str, row: dict, field: str) -> str:
    if table in ("DeletedMessage", "EditedMessage"):
        return (f"ayu-row-v1:{table}:{row['userId']}:{row['dialogId']}:"
                f"{row['messageId']}:{field}")
    if table == "DeletedExtra":
        return (f"ayu-row-v1:DeletedExtra:{row['userId']}:{row['dialogId']}:"
                f"{row['messageId']}:{field}")
    if table == "DeletedMarkup":
        return (f"ayu-row-v1:DeletedMarkup:{row['userId']}:{row['dialogId']}:"
                f"{row['messageId']}:{field}")
    if table == "KeptDialog":
        return f"ayu-row-v1:KeptDialog:{row['userId']}:{row['dialogId']}:0:{field}"
    if table == "KeptTopic":
        return (f"ayu-row-v1:KeptTopic:{row['userId']}:{row['dialogId']}:"
                f"{int(row['rootId'])}:{field}")
    if table == "KnownUser":
        return (f"ayu-row-v1:KnownUser:{row['userId']}:{int(row['peerId'])}:"
                f"0:{field}")
    if table == "RegexFilter":
        if field == "text" and isinstance(row.get("dialogId"), int):
            dialog = row["dialogId"]
            return (f"ayu-regex-filter-v2:dialog:{dialog}:"
                    f"{len(row['id'])}:{row['id'].decode()}:text")
        return (f"ayu-regex-filter-v2:shared:0:{len(row['id'])}:"
                f"{row['id'].decode()}:text")
    raise KeyError((table, field))


def legacy_regex_context(row: dict, field: str) -> str:
    dialog = row.get("dialogId") or 0
    return f"ayu-row-v1:RegexFilter:0:{dialog}:0:{field}"


def apply_envelopes(tables, envelopes):
    """Return stored tables; leave the plaintext tables untouched."""
    stored = {name: [dict(row) for row in rows] for name, rows in tables.items()}
    for table, by_pk in envelopes.items():
        if not by_pk:
            continue
        for row in stored[table]:
            pk = "id" if table == "RegexFilter" else "fakeId"
            key = row[pk]
            key = key.decode() if isinstance(key, bytes) else str(key)
            spec = by_pk.get(key)
            if not spec:
                continue
            for field, (kind, mode) in spec.items():
                value = row[field]
                if value in ("", b"", None):
                    continue
                context = (legacy_regex_context(row, field)
                           if mode == "regex-legacy" else row_context(table, row, field))
                if kind == "text":
                    if mode == "ayu1":
                        sealed = fgv_seal(str(value).encode(), context)
                        row[field] = "ayu1:" + base64.b64encode(sealed).decode()
                    elif mode in ("ayu2", "regex-legacy"):
                        sealed = fgv_seal(str(value).encode(), context)
                        row[field] = "ayu2:" + base64.b64encode(sealed).decode()
                    else:
                        raise ValueError(mode)
                else:
                    if mode == "fgv1":
                        row[field] = fgv_seal(value, context, bound=False,
                                              magic=MAGIC_FGV1)
                    elif mode == "fgv2":
                        row[field] = fgv_seal(value, context)
                    else:
                        raise ValueError(mode)
    return stored


def secret_chat_payload(row: dict) -> bytes:
    def i32(v): return struct.pack("<i", int(v))
    def i64(v): return struct.pack("<q", int(v))
    def write_bytes(data: bytes) -> bytes:
        if len(data) < 254:
            head = bytes([len(data)])
        else:
            head = bytes([254]) + len(data).to_bytes(3, "little")
        body = head + data
        return body + b"\0" * ((-len(body)) % 4)
    out = i32(0x32524359)
    out += i64(row["accessHash"]) + i64(row["peerUserId"])
    out += i32(row["creator"]) + i32(row["state"]) + i64(row["fingerprint"])
    out += i32(row["myIn"]) + i32(row["myOut"]) + i32(row["hisIn"])
    out += i32(row["hisLayer"]) + i32(row["date"]) + i32(row["lastDate"])
    out += i32(row["unread"])
    out += write_bytes(row["keyData"])
    return out


def secret_message_payload(row: dict) -> bytes:
    def i32(v): return struct.pack("<i", int(v))
    def write_bytes(data: bytes) -> bytes:
        if len(data) < 254:
            head = bytes([len(data)])
        else:
            head = bytes([254]) + len(data).to_bytes(3, "little")
        body = head + data
        return body + b"\0" * ((-len(body)) % 4)
    out = i32(0x32595041)
    out += i32(row["outgoing"]) + i32(row["date"]) + i32(row["kind"])
    out += i32(row["seqIn"]) + i32(row["seqOut"])
    out += write_bytes(row["meta"]) + write_bytes(row["text"].encode())
    return out


def apply_secrets(stored, secrets):
    chats = {r["fakeId"]: r for r in stored["SecretChat"]}
    messages = {r["fakeId"]: r for r in stored["SecretMessage"]}
    for key, payload in secrets.items():
        table, fake_id = key.split(":")
        fake_id = int(fake_id)
        if table == "SecretChat":
            row = chats[fake_id]
            plain = secret_chat_payload(payload)
            context = f"chat:{row['userId']}:{row['chatId']}"
            row["keyData"] = fgv_seal(plain, context)
        else:
            row = messages[fake_id]
            plain = secret_message_payload(payload)
            context = f"msg:{row['userId']}:{row['chatId']}:{row['randomId']}"
            row["payload"] = fgv_seal(plain, context)


def decode_secret_chat(blob: bytes, row: dict) -> dict:
    plain = fgv_open(blob, f"chat:{row['userId']}:{row['chatId']}")
    pos = 0
    def take(n):
        nonlocal pos
        value = plain[pos:pos + n]
        pos += n
        return value
    def i32(): return struct.unpack("<i", take(4))[0]
    def i64(): return struct.unpack("<q", take(8))[0]
    def read_bytes():
        nonlocal pos
        first = plain[pos]
        pos += 1
        if first == 254:
            length = int.from_bytes(plain[pos:pos + 3], "little")
            pos += 3
        else:
            length = first
        value = plain[pos:pos + length]
        pos += length
        pos += (-pos) % 4
        return value
    out = {}
    assert i32() == 0x32524359
    out["accessHash"] = i64(); out["peerUserId"] = i64()
    out["creator"] = i32(); out["state"] = i32(); out["fingerprint"] = i64()
    out["myIn"] = i32(); out["myOut"] = i32(); out["hisIn"] = i32()
    out["hisLayer"] = i32(); out["date"] = i32(); out["lastDate"] = i32()
    out["unread"] = i32(); out["keyData"] = read_bytes()
    return out


def decode_secret_message(blob: bytes, row: dict) -> dict:
    plain = fgv_open(
        blob, f"msg:{row['userId']}:{row['chatId']}:{row['randomId']}")
    pos = 0
    def take(n):
        nonlocal pos
        value = plain[pos:pos + n]
        pos += n
        return value
    def i32(): return struct.unpack("<i", take(4))[0]
    def read_bytes():
        nonlocal pos
        first = plain[pos]
        pos += 1
        if first == 254:
            length = int.from_bytes(plain[pos:pos + 3], "little")
            pos += 3
        else:
            length = first
        value = plain[pos:pos + length]
        pos += length
        pos += (-pos) % 4
        return value
    out = {}
    assert i32() == 0x32595041
    out["outgoing"] = i32(); out["date"] = i32(); out["kind"] = i32()
    out["seqIn"] = i32(); out["seqOut"] = i32()
    out["meta"] = read_bytes(); out["text"] = read_bytes().decode()
    return out


# ---------------------------------------------------------------------------
# SQLite serialization.
# ---------------------------------------------------------------------------

def create_schema(conn: sqlite3.Connection):
    for table, columns in TABLES.items():
        defs = []
        for name, kind, extra in columns:
            part = f'"{name}" {kind}'
            if extra == "pk":
                part += " PRIMARY KEY AUTOINCREMENT" if name == "fakeId" else " PRIMARY KEY"
            defs.append(part)
        conn.execute(f'CREATE TABLE "{table}" ({", ".join(defs)})')
    for name, table, columns in INDEXES:
        cols = ", ".join(f'"{c}"' for c in columns)
        conn.execute(f'CREATE INDEX "{name}" ON "{table}" ({cols})')


def insert_rows(conn: sqlite3.Connection, tables):
    for table, rows in tables.items():
        if not rows:
            continue
        columns = [name for name, _, _ in TABLES[table]]
        placeholders = ", ".join("?" for _ in columns)
        names = ", ".join(f'"{c}"' for c in columns)
        for row in rows:
            conn.execute(
                f'INSERT INTO "{table}" ({names}) VALUES ({placeholders})',
                [row.get(c) for c in columns])


def build_sqlite(tables) -> bytes:
    with tempfile.TemporaryDirectory(prefix="freshgram-fixture-") as tmp:
        path = Path(tmp) / "ayudata.db"
        conn = sqlite3.connect(path)
        try:
            create_schema(conn)
            insert_rows(conn, tables)
            conn.commit()
            check = conn.execute("PRAGMA integrity_check").fetchone()[0]
            if check != "ok":
                raise RuntimeError(f"fixture integrity_check: {check}")
            conn.execute("PRAGMA journal_mode=DELETE")
            conn.commit()
        finally:
            conn.close()
        return path.read_bytes()


def open_sqlite_bytes(data: bytes) -> sqlite3.Connection:
    tmp = tempfile.NamedTemporaryFile(prefix="freshgram-read-", suffix=".db",
                                      delete=False)
    tmp.write(data)
    tmp.close()
    conn = sqlite3.connect(tmp.name)
    conn.row_factory = sqlite3.Row
    os.unlink(tmp.name)
    return conn


# ---------------------------------------------------------------------------
# Manifest and verification helpers.
# ---------------------------------------------------------------------------

def canonical_value(value):
    if isinstance(value, bytes):
        return {"b64": base64.b64encode(value).decode()}
    return value


def table_pk(table: str) -> str:
    return "id" if table in ("RegexFilter", "SchemaVersion") else "fakeId"


def canonical_tables(tables):
    out = {}
    for table, rows in tables.items():
        pk = table_pk(table)
        if table in ("SecretChat", "SecretMessage"):
            # The row payloads are sealed as a whole and checked separately.
            out[table] = {"count": len(rows), "sha256": None, "rows": []}
            continue
        ordered = sorted(rows, key=lambda r: (str(r[pk])))
        encoded = [
            {k: canonical_value(v) for k, v in row.items()}
            for row in ordered
        ]
        digest = hashlib.sha256(
            json.dumps(encoded, sort_keys=True, separators=(",", ":"),
                       ensure_ascii=False).encode()).hexdigest()
        out[table] = {"count": len(ordered), "sha256": digest, "rows": encoded}
    return out


def read_table(conn: sqlite3.Connection, table: str):
    columns = [name for name, _, _ in TABLES[table]]
    names = ", ".join(f'"{c}"' for c in columns)
    return [dict(row) for row in conn.execute(f'SELECT {names} FROM "{table}"')]


def decode_envelopes(table: str, rows: list[dict], envelopes: dict):
    decoded = []
    for row in rows:
        row = dict(row)
        pk = table_pk(table)
        key = row[pk]
        key = key.decode() if isinstance(key, bytes) else str(key)
        spec = envelopes.get(table, {}).get(key, {})
        for field, (kind, mode) in spec.items():
            value = row[field]
            if kind == "text":
                prefix = value[:5]
                if prefix not in ("ayu1:", "ayu2:"):
                    continue
                sealed = base64.b64decode(value[5:])
                if not sealed.startswith((MAGIC_FGV1, MAGIC_FGV2)):
                    continue
                context = (legacy_regex_context(row, field)
                           if mode == "regex-legacy"
                           else row_context(table, row, field))
                row[field] = fgv_open(sealed, context).decode()
            else:
                if not value.startswith((MAGIC_FGV1, MAGIC_FGV2)):
                    continue
                if mode == "fgv1":
                    row[field] = fgv_open(value, "")
                else:
                    context = (legacy_regex_context(row, field)
                               if mode == "regex-legacy"
                               else row_context(table, row, field))
                    row[field] = fgv_open(value, context)
        decoded.append(row)
    return decoded


def sha256_file(path: Path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


# ---------------------------------------------------------------------------
# Generate.
# ---------------------------------------------------------------------------

def write_file(path: Path, data: bytes):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    path.chmod(0o600)


def generate(out: Path):
    if out.exists():
        shutil.rmtree(out)
    tables, envelopes, secrets = build_dataset()
    stored = apply_envelopes(tables, envelopes)
    apply_secrets(stored, secrets)
    plain_db = build_sqlite(stored)
    canonical = canonical_tables(tables)

    base = out / "synthetic-v3"
    files = []

    def emit(profile: str, relative: str, data: bytes, fmt: str, context: str):
        path = base / profile / relative
        write_file(path, data)
        files.append({
            "profile": profile,
            "path": str(path.relative_to(out)),
            "format": fmt,
            "context": context,
            "size": len(data),
            "sha256": hashlib.sha256(data).hexdigest(),
        })

    emit("fgv2", "tdata/ayudata.enc",
         fgv_seal(plain_db, SNAPSHOT_CONTEXT), "FGV2", SNAPSHOT_CONTEXT)
    emit("fgv2", "tdata/ayu_backups/" + BACKUP_NAME,
         fgv_seal(plain_db, BACKUP_CONTEXT), "FGV2", BACKUP_CONTEXT)
    emit("fgv1", "tdata/ayudata.enc",
         fgv_seal(plain_db, SNAPSHOT_CONTEXT, bound=False, magic=MAGIC_FGV1),
         "FGV1", SNAPSHOT_CONTEXT)
    emit("ayv1", "tdata/ayudata.enc", ayv1_seal(plain_db), "AYV1", "")
    emit("plain", "tdata/ayudata.db", plain_db, "PLAIN", "")
    emit("ayv2", "tdata/fresh_backups/freshdata_backup_1700000000.enc",
         ayv2_seal(plain_db), "AYV2", "")

    good = fgv_seal(plain_db, SNAPSHOT_CONTEXT)
    bad_tag = bytearray(good)
    bad_tag[-1] ^= 0x01
    emit("corrupt-tag", "tdata/ayudata.enc", bytes(bad_tag), "FGV2",
         SNAPSHOT_CONTEXT)
    emit("wrong-context", "tdata/ayudata.enc",
         fgv_seal(plain_db, "ayu-backup-v1:not-a-snapshot"), "FGV2",
         SNAPSHOT_CONTEXT)
    emit("truncated", "tdata/ayudata.enc", good[:-7], "FGV2",
         SNAPSHOT_CONTEXT)
    wrong_key = hashlib.sha256(b"another synthetic key").digest() * 8
    emit("wrong-key", "tdata/ayudata.enc",
         fgv_seal(plain_db, SNAPSHOT_CONTEXT, key=vault_key(wrong_key)),
         "FGV2", SNAPSHOT_CONTEXT)

    # A second snapshot with only plaintext fields and a plaintext legacy
    # ayudata.db beside it, to exercise the old import path.
    plain_only = {name: [dict(r) for r in rows] for name, rows in tables.items()}
    for table in ("DeletedMessage", "EditedMessage", "DeletedExtra",
                  "DeletedMarkup", "KeptDialog", "KeptTopic", "KnownUser",
                  "RegexFilter"):
        for row in plain_only[table]:
            for field, (kind, _) in envelopes.get(table, {}).get(
                    str(row.get("fakeId", row.get("id"))), {}).items():
                if kind == "text":
                    row[field] = str(row[field])
                else:
                    row[field] = bytes(row[field])
    apply_secrets(plain_only, {
        "SecretChat:60": secrets["SecretChat:60"],
        "SecretMessage:61": secrets["SecretMessage:61"],
    })
    legacy_db = build_sqlite(plain_only)
    emit("legacy-plain", "tdata/ayudata.db", legacy_db, "PLAIN", "")

    manifest = {
        "fixture_version": 1,
        "note": "synthetic data only; no real tdata, keys or credentials",
        "local_key": {
            "seed": LOCAL_KEY_SEED.decode(),
            "sha256": hashlib.sha256(AUTH_KEY).hexdigest(),
            "vault_key_sha256": vault_key().hex(),
        },
        "contexts": {
            "snapshot": SNAPSHOT_CONTEXT,
            "backup": BACKUP_CONTEXT,
            "field": "ayu-row-v1:<table>:<userId>:<dialogId>:<messageId>:<field>",
            "regex": "ayu-regex-filter-v2:<dialog|shared>:<dialogId>:<idLen>:<id>:text",
            "regex_legacy": "ayu-row-v1:RegexFilter:0:<dialogId>:0:text",
            "secret_chat": "chat:<userId>:<chatId>",
            "secret_message": "msg:<userId>:<chatId>:<randomId>",
        },
        "dataset_sha256": hashlib.sha256(
            json.dumps(canonical, sort_keys=True, separators=(",", ":"),
                       ensure_ascii=False).encode()).hexdigest(),
        "canonical": canonical,
        "secrets": {key: {k: canonical_value(v) for k, v in value.items()}
                    for key, value in secrets.items()},
        "files": files,
    }
    write_file(out / "manifest.json",
               json.dumps(manifest, indent=2, ensure_ascii=False).encode() + b"\n")
    write_file(out / "SHA256SUMS", "".join(
        f'{item["sha256"]}  {item["path"]}\n' for item in files).encode())

    print(f"generated {len(files)} files under {out}")
    print(f"dataset sha256 {manifest['dataset_sha256']}")
    for table, info in canonical.items():
        digest = (info["sha256"] or "sealed-payload")[:16]
        print(f"  {table:28} {info['count']:3} rows  {digest}")


# ---------------------------------------------------------------------------
# Verify.
# ---------------------------------------------------------------------------

def load_snapshot(path: Path, fmt: str, context: str) -> bytes:
    data = path.read_bytes()
    if fmt == "FGV2":
        return fgv_open(data, context)
    if fmt == "FGV1":
        return fgv_open(data, context)
    if fmt == "AYV1":
        return ayv1_open(data)
    if fmt == "AYV2":
        return ayv2_open(data)
    if fmt == "PLAIN":
        return data
    raise ValueError(fmt)


def from_canonical(value):
    if isinstance(value, dict) and set(value) == {"b64"}:
        return base64.b64decode(value["b64"])
    return value


def verify(out: Path):
    manifest = json.loads((out / "manifest.json").read_text())
    tables, envelopes, secrets = build_dataset()
    expected = canonical_tables(tables)
    manifest_secrets = {
        key: {k: from_canonical(v) for k, v in value.items()}
        for key, value in manifest["secrets"].items()
    }
    failures = []

    if manifest["canonical"] != expected:
        failures.append("manifest canonical dataset differs from builder")

    for entry in manifest["files"]:
        path = out / entry["path"]
        if not path.exists():
            failures.append(f"{entry['path']}: missing")
            continue
        digest = sha256_file(path)
        if digest != entry["sha256"]:
            failures.append(f"{entry['path']}: sha256 mismatch")
        try:
            if entry["profile"] in ("corrupt-tag", "wrong-context",
                                    "truncated", "wrong-key"):
                try:
                    load_snapshot(path, entry["format"], entry["context"])
                except Exception:
                    pass
                else:
                    failures.append(f"{entry['path']}: corrupt file was accepted")
                continue
            plain = load_snapshot(path, entry["format"], entry["context"])
            conn = open_sqlite_bytes(plain)
            try:
                for table in TABLES:
                    rows = read_table(conn, table)
                    decoded = decode_envelopes(table, rows, envelopes)
                    got = canonical_tables({table: decoded})[table]
                    want = expected[table]
                    if got["count"] != want["count"] or got["sha256"] != want["sha256"]:
                        failures.append(
                            f"{entry['path']}: {table} mismatch "
                            f"({got['count']}/{want['count']})")
                # secret payloads
                chat_rows = read_table(conn, "SecretChat")
                chat = decode_secret_chat(chat_rows[0]["keyData"], chat_rows[0])
                want_chat = manifest_secrets["SecretChat:60"]
                for key, value in want_chat.items():
                    # chatId lives in the row key, not in the sealed payload.
                    if key in ("chatId",):
                        continue
                    if chat.get(key) != value:
                        failures.append(
                            f"{entry['path']}: SecretChat.{key} mismatch")
                msg_rows = read_table(conn, "SecretMessage")
                msg = decode_secret_message(msg_rows[0]["payload"], msg_rows[0])
                want_msg = manifest_secrets["SecretMessage:61"]
                for key, value in want_msg.items():
                    # chatId/randomId are row columns and AAD inputs, not payload.
                    if key in ("chatId", "randomId"):
                        continue
                    if msg.get(key) != value:
                        failures.append(
                            f"{entry['path']}: SecretMessage.{key} mismatch")
            finally:
                conn.close()
        except Exception as exc:  # noqa: BLE001
            failures.append(f"{entry['path']}: {type(exc).__name__}: {exc}")

    # AYV1/AYV2 pure round-trips, independent of SQLite.
    for payload in (b"", b"x", b"x" * 15, b"x" * 16, b"x" * 17,
                    os.urandom(4096)):
        if ayv1_open(ayv1_seal(payload)) != payload:
            failures.append(f"AYV1 round-trip failed for {len(payload)} bytes")
    big = os.urandom((1 << 20) + 123)
    if ayv2_open(ayv2_seal(big)) != big:
        failures.append("AYV2 round-trip failed for multi-block payload")

    if failures:
        print(f"FAIL ({len(failures)} problems)")
        for failure in failures:
            print("  -", failure)
        return 1
    print(f"OK: {len(manifest['files'])} files, "
          f"{sum(i['count'] for i in expected.values())} canonical rows")
    return 0


def show(out: Path):
    manifest = json.loads((out / "manifest.json").read_text())
    print(json.dumps({
        "dataset_sha256": manifest["dataset_sha256"],
        "files": manifest["files"],
        "tables": {k: v["count"] for k, v in manifest["canonical"].items()},
    }, indent=2))
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("generate", "verify", "show"))
    parser.add_argument("--out", type=Path, default=DEFAULT_OUT)
    args = parser.parse_args(argv)
    if args.command == "generate":
        generate(args.out)
        return 0
    if args.command == "verify":
        return verify(args.out)
    return show(args.out)


if __name__ == "__main__":
    sys.exit(main())
