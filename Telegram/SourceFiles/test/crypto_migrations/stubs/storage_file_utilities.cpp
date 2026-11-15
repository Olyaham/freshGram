#include "storage/details/storage_file_utilities.h"
#include "logs.h"

#include <QtCore/QtEndian>

#include <openssl/aes.h>
#include <openssl/sha.h>

#include <array>
#include <cstring>

namespace Storage::details {
namespace {

using Sha1 = std::array<uint8_t, SHA_DIGEST_LENGTH>;

[[nodiscard]] Sha1 Hash(const QByteArray &data) {
	auto result = Sha1();
	SHA1(
		reinterpret_cast<const unsigned char*>(data.constData()),
		size_t(data.size()),
		result.data());
	return result;
}

void Crypt(
		const QByteArray &input,
		QByteArray &output,
		const MTP::AuthKeyPtr &authKey,
		const uint8_t *msgKey,
		int direction) {
	auto key = MTPint128();
	std::memcpy(key.data(), msgKey, key.size());
	auto aesKey = MTPint256();
	auto aesIV = MTPint256();
	authKey->prepareAES_oldmtp(key, aesKey, aesIV, false);
	auto aes = AES_KEY();
	if (direction == AES_ENCRYPT) {
		AES_set_encrypt_key(aesKey.data(), 256, &aes);
	} else {
		AES_set_decrypt_key(aesKey.data(), 256, &aes);
	}
	output.resize(input.size());
	AES_ige_encrypt(
		reinterpret_cast<const unsigned char*>(input.constData()),
		reinterpret_cast<unsigned char*>(output.data()),
		unsigned(input.size()),
		&aes,
		aesIV.data(),
		direction);
}

} // namespace

EncryptedDescriptor::EncryptedDescriptor() = default;

EncryptedDescriptor::EncryptedDescriptor(uint32 size) {
	data.resize(sizeof(uint32));
	buffer.setBuffer(&data);
	buffer.open(QIODevice::WriteOnly);
	buffer.seek(sizeof(uint32));
	stream.setDevice(&buffer);
	stream.setVersion(QDataStream::Qt_5_1);
}

EncryptedDescriptor::~EncryptedDescriptor() {
	finish();
}

void EncryptedDescriptor::finish() {
	if (stream.device()) {
		stream.setDevice(nullptr);
	}
	if (buffer.isOpen()) {
		buffer.close();
	}
	buffer.setBuffer(nullptr);
}

QByteArray PrepareEncrypted(
		EncryptedDescriptor &descriptor,
		const MTP::AuthKeyPtr &key) {
	descriptor.finish();
	auto &plain = descriptor.data;
	const auto size = uint32(plain.size());
	auto fullSize = size;
	if (fullSize & 0x0F) {
		fullSize += 0x10 - (fullSize & 0x0F);
		const auto previous = plain.size();
		plain.resize(fullSize);
		for (auto i = previous; i != plain.size(); ++i) {
			plain[i] = char((i * 37 + 19) & 255);
		}
	}
	const auto length = qToLittleEndian(size);
	std::memcpy(plain.data(), &length, sizeof(length));
	const auto digest = Hash(plain);
	auto encrypted = QByteArray(16, Qt::Uninitialized);
	std::memcpy(encrypted.data(), digest.data(), 16);
	auto cipher = QByteArray();
	Crypt(plain, cipher, key, digest.data(), AES_ENCRYPT);
	encrypted.append(cipher);
	return encrypted;
}

} // namespace Storage::details

#include "tdesktop_ayv1_decoder.inc"
