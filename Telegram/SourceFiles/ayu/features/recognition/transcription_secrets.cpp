// This is the source code of freshGram.
#include "ayu/features/recognition/transcription_secrets.h"

#include "ayu/data/fresh_vault.h"
#include "ayu/secret/secret_vault.h"

#include <QtCore/QByteArray>

namespace AyuRecognition {

QString SealTranscriptionSecret(
		const QString &plain,
		QString &stored,
		const std::string &context) {
	if (plain.isEmpty()
		|| !FreshVault::HasKey()
		|| !FreshSecret::Vault::Available()) {
		return stored;
	}
	const auto bytes = plain.toUtf8();
	const auto sealed = FreshSecret::Vault::Seal(
		FreshSecret::Bytes(bytes.begin(), bytes.end()), context);
	if (sealed.empty()) {
		return stored;
	}
	stored = QString::fromLatin1(QByteArray(
		reinterpret_cast<const char*>(sealed.data()), sealed.size()).toBase64());
	return stored;
}

QString OpenTranscriptionSecret(
		const QString &stored,
		const std::string &context) {
	if (stored.isEmpty() || !FreshVault::HasKey()) {
		return QString();
	}
	auto plain = QByteArray();
	const auto bytes = QByteArray::fromBase64(stored.toLatin1());
	const auto sealed = FreshSecret::Bytes(bytes.begin(), bytes.end());
	if (FreshSecret::Vault::IsSealed(sealed)) {
		auto opened = FreshSecret::Bytes();
		return FreshSecret::Vault::Open(sealed, opened, context)
			? QString::fromUtf8(
				reinterpret_cast<const char*>(opened.data()),
				opened.size())
			: QString();
	} else if (!FreshVault::Unseal(bytes, plain, true)) {
		return QString();
	}
	return QString::fromUtf8(plain);
}

} // namespace AyuRecognition
