#include "core/application.h"

#include <QtCore/QByteArray>
#include <QtCore/QString>

#include "ayu/data/fresh_vault.h"
#include "ayu/features/recognition/transcription_secrets.h"
#include "ayu/secret/secret_vault.h"

#include <cstdlib>
#include <iostream>

void RunDatabaseMigrationTests();

namespace {

using FreshSecret::Bytes;
namespace Vault = FreshSecret::Vault;

void Require(bool condition, const char *message) {
	if (!condition) {
		std::cerr << message << '\n';
		std::exit(1);
	}
}

[[nodiscard]] Bytes FromHex(const char *hex) {
	const auto raw = QByteArray::fromHex(hex);
	return Bytes(raw.begin(), raw.end());
}

void Fgv1MigratesToFgv2() {
	TestRuntime::ResetKey();
	const auto legacy = FromHex(
		"46475631000102030405060708090a0b1461c62116d836f1ee8c1c54c7e18499"
		"5aeb18694151358b87d3a7718a77b7742d784b");
	const auto expected = FromHex("6b6e6f776e007661756c74ff7061796c6f6164");
	auto opened = Bytes();
	Require(Vault::Open(legacy, opened, "golden:context"), "FGV1 fixture rejected");
	Require(!Vault::IsBound(legacy), "FGV1 incorrectly marked context-bound");
	Require(opened == expected, "FGV1 plaintext mismatch");

	const auto migrated = Vault::Seal(opened, "golden:context");
	Require(Vault::IsBound(migrated), "new envelope is not FGV2");
	opened.clear();
	Require(Vault::Open(migrated, opened, "golden:context"), "FGV2 fixture rejected");
	Require(opened == expected, "FGV2 plaintext mismatch");
	Require(!Vault::Open(migrated, opened, "other-context"), "FGV2 accepted wrong context");
}

void Ayv1TranscriptionSecretMigratesToFgv2() {
	TestRuntime::ResetKey();
	const auto localKey = Core::App().domain().local().localKey();
	FreshVault::SetKey(localKey);
	const auto legacyBytes = FromHex(
		"415956319846ce4ebd51aad566f13282fb52077314598c48c465490d63b53abc"
		"4aaf966868787b1dbb54cb44531b83b785eb19eb366ca01402dd22d19b17bc76"
		"869f489f");
	const auto legacyStored = QString::fromLatin1(QByteArray(
		reinterpret_cast<const char*>(legacyBytes.data()),
		qsizetype(legacyBytes.size())).toBase64());
	const auto context = std::string("transcription:synthetic");
	const auto plain = QString::fromLatin1("legacy AYV1 payload\0bytes", 25);
	Require(
		AyuRecognition::OpenTranscriptionSecret(legacyStored, context) == plain,
		"AYV1 transcription fixture rejected");

	auto migratedStored = legacyStored;
	Require(
		AyuRecognition::SealTranscriptionSecret(plain, migratedStored, context)
			== migratedStored,
		"transcription secret was not saved");
	const auto migrated = QByteArray::fromBase64(migratedStored.toLatin1());
	Require(migrated.startsWith("FGV2"), "AYV1 save did not migrate to FGV2");
	Require(
		AyuRecognition::OpenTranscriptionSecret(migratedStored, context) == plain,
		"migrated transcription secret did not roundtrip");
	Require(
		AyuRecognition::OpenTranscriptionSecret(migratedStored, "other-context").isEmpty(),
		"migrated secret accepted a different context");

	TestRuntime::ResetKey(77);
	FreshVault::SetKey(Core::App().domain().local().localKey());
	Require(
		AyuRecognition::OpenTranscriptionSecret(legacyStored, context).isEmpty(),
		"AYV1 fixture opened with a different synthetic key");
}

} // namespace

int main() {
	Fgv1MigratesToFgv2();
	Ayv1TranscriptionSecretMigratesToFgv2();
	RunDatabaseMigrationTests();
	return 0;
}
