/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "storage/storage_domain.h"

#include "ayu/features/fake_passcode/fake_passcode.h"
#include "core/version.h"
#include "storage/details/storage_file_utilities.h"
#include "storage/serialize_common.h"
#include "mtproto/mtproto_auth_key.h"
#include "mtproto/mtproto_config.h"
#include "main/main_domain.h"
#include "main/main_account.h"
#include "wallet/wallet_vault.h"
#include "base/random.h"
#include "ayu/ayu_settings.h"
#include "ayu/data/fresh_vault.h"
#include "crl/crl_async.h"
#include "crl/crl_on_main.h"
#include "tgw/tgw_storage.h"

#include "base/openssl_help.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>

#include <openssl/crypto.h>

namespace Storage {
namespace {

using namespace details;

// "KD2\0", the key file trailer of Telegram Desktop since 7.3.
constexpr auto kKeyDataMagic = quint32(0x4B443200);
constexpr auto kKeyDataFormatVersion = quint32(2);
constexpr auto kMaxWrapCount = quint32(2);
constexpr auto kWrapSaltMinSize = 8;

struct KeyFile {
	QByteArray salt;
	QByteArray keyEncrypted;
	QByteArray infoEncrypted;
	Storage::PasscodeKdf kdf;
	std::optional<PasscodeWrap> wrap;
	quint32 generation = 0;
	bool wrapped = false;
};

enum class ReadKeyFileResult {
	Success,
	UnknownKdf,
	Failed,
};

[[nodiscard]] QString BaseGlobalPath() {
	return cWorkingDir() + u"tdata/"_q;
}

[[nodiscard]] QString ComputeKeyName(const QString &dataName) {
	// We dropped old test authorizations when migrated to multi auth.
	//return "key_" + dataName + (cTestMode() ? "[test]" : "");
	return "key_" + dataName;
}

[[nodiscard]] QString ComputeWalletKeyringName(const QString &dataName) {
	return u"wallet_keyring_"_q + dataName;
}

[[nodiscard]] QByteArray RandomSalt() {
	auto result = QByteArray(LocalEncryptSaltSize, Qt::Uninitialized);
	base::RandomFill(result.data(), result.size());
	return result;
}

[[nodiscard]] ReadKeyFileResult ReadWrappedTrailer(
		const QByteArray &trailer,
		KeyFile &file) {
	auto stream = QDataStream(trailer);
	stream.setVersion(QDataStream::Qt_5_1);
	auto magic = quint32();
	auto version = quint32();
	auto count = quint32();
	stream >> magic >> version >> file.generation >> count;
	if (stream.status() != QDataStream::Ok
		|| magic != kKeyDataMagic
		|| version > kKeyDataFormatVersion) {
		return ReadKeyFileResult::UnknownKdf;
	} else if (count > kMaxWrapCount) {
		LOG(("App Error: bad key data wrap count: %1").arg(count));
		return ReadKeyFileResult::Failed;
	}
	file.wrapped = true;
	auto unknown = false;
	for (auto i = quint32(); i != count; ++i) {
		auto kind = quint32();
		auto generation = quint32();
		auto wrap = PasscodeWrap();
		stream
			>> kind
			>> generation
			>> wrap.kdf.memoryKiB
			>> wrap.kdf.iterations
			>> wrap.kdf.lanes
			>> wrap.salt
			>> wrap.keyEncrypted;
		if (!CheckStreamStatus(stream)
			|| wrap.salt.size() < kWrapSaltMinSize) {
			return ReadKeyFileResult::Failed;
		} else if (generation != file.generation) {
			continue;
		} else if (file.wrap) {
			LOG(("App Error: duplicate key data wrap generation."));
			return ReadKeyFileResult::Failed;
		}
		wrap.kdf.type = PasscodeKdfType(kind);
		if (kind > quint32(PasscodeKdfType::Scrypt)
			|| !PasscodeKdfValid(wrap.kdf)) {
			unknown = true;
		}
		file.wrap = std::move(wrap);
	}
	return unknown
		? ReadKeyFileResult::UnknownKdf
		: ReadKeyFileResult::Success;
}

[[nodiscard]] ReadKeyFileResult ReadKeyFile(
		QDataStream &stream,
		KeyFile &file) {
	auto trailer = QByteArray();
	stream >> file.salt >> file.keyEncrypted >> file.infoEncrypted;
	if (!stream.atEnd()) {
		stream >> trailer;
	}
	if (!CheckStreamStatus(stream)) {
		return ReadKeyFileResult::Failed;
	} else if (file.salt.size() != LocalEncryptSaltSize) {
		LOG(("App Error: bad salt in info file, size: %1"
			).arg(file.salt.size()));
		return ReadKeyFileResult::Failed;
	} else if (trailer.isEmpty()) {
		return ReadKeyFileResult::Success;
	} else if (const auto kdf = DeserializePasscodeKdf(trailer)) {
		file.kdf = *kdf;
		return ReadKeyFileResult::Success;
	}
	return ReadWrappedTrailer(trailer, file);
}

[[nodiscard]] QByteArray SerializeWrappedTrailer(
		quint32 generation,
		const PasscodeWrap &wrap) {
	auto result = QByteArray();
	auto stream = QDataStream(&result, QIODevice::WriteOnly);
	stream.setVersion(QDataStream::Qt_5_1);
	stream
		<< kKeyDataMagic
		<< kKeyDataFormatVersion
		<< generation
		<< quint32(1)
		<< quint32(wrap.kdf.type)
		<< generation
		<< wrap.kdf.memoryKiB
		<< wrap.kdf.iterations
		<< wrap.kdf.lanes
		<< wrap.salt
		<< wrap.keyEncrypted;
	return result;
}

[[nodiscard]] std::optional<PasscodeWrap> WrapToOpen(
		const KeyFile &file,
		bool withPasscode) {
	if (!file.wrapped) {
		return PasscodeWrap{ file.kdf, file.salt, file.keyEncrypted };
	} else if (withPasscode) {
		return file.wrap;
	} else if (file.keyEncrypted.isEmpty()) {
		return std::nullopt;
	}
	return PasscodeWrap{
		Storage::PasscodeKdf(),
		file.salt,
		file.keyEncrypted
	};
}

[[nodiscard]] bool SameWrapKey(
		const PasscodeWrap &a,
		const PasscodeWrap &b) {
	return (a.kdf == b.kdf) && (a.salt == b.salt);
}

[[nodiscard]] QByteArray WrapLocalKey(
		const MTP::AuthKeyPtr &localKey,
		const MTP::AuthKeyPtr &wrapKey) {
	Expects(localKey != nullptr);
	Expects(wrapKey != nullptr);

	auto data = EncryptedDescriptor(MTP::AuthKey::kSize);
	localKey->write(data.stream);
	return PrepareEncrypted(data, wrapKey);
}

[[nodiscard]] MTP::AuthKeyPtr UnwrapLocalKey(
		const QByteArray &encrypted,
		const MTP::AuthKeyPtr &wrapKey) {
	if (!wrapKey) {
		return nullptr;
	}
	auto data = EncryptedDescriptor();
	if (!DecryptLocal(data, encrypted, wrapKey)) {
		return nullptr;
	}
	const auto key = Serialize::read<MTP::AuthKey::Data>(data.stream);
	if (data.stream.status() != QDataStream::Ok || !data.stream.atEnd()) {
		return nullptr;
	}
	return std::make_shared<MTP::AuthKey>(key);
}

[[nodiscard]] bool WrapOpensLocalKey(
		const QByteArray &encrypted,
		const MTP::AuthKeyPtr &wrapKey,
		const MTP::AuthKeyPtr &localKey) {
	const auto recovered = UnwrapLocalKey(encrypted, wrapKey);
	return recovered && recovered->equals(localKey);
}

[[nodiscard]] Storage::PasscodeKdf CurrentDefaultPasscodeKdf() {
	const auto kdf = details::DefaultPasscodeKdf();
	return {
		.type = Storage::PasscodeKdfType(kdf.kind),
		.memoryKiB = kdf.memory,
		.iterations = kdf.time,
		.lanes = kdf.parallel,
	};
}

} // namespace

PasscodeVerification::PasscodeVerification(quint64 nonce)
: _nonce(nonce) {
}

PasscodeDerivation::PasscodeDerivation(
		std::optional<PasscodeWrap> wrap,
		const QByteArray &passcode)
: _wrap(std::move(wrap))
, _passcode(passcode.constData(), passcode.size()) {
}

PasscodeDerivation::PasscodeDerivation(PasscodeDerivation &&other) noexcept
: _wrap(base::take(other._wrap))
, _passcode(base::take(other._passcode))
, _key(base::take(other._key))
, _cleansed(base::take(other._cleansed)) {
}

PasscodeDerivation &PasscodeDerivation::operator=(
		PasscodeDerivation &&other) noexcept {
	cleanse();
	_wrap = base::take(other._wrap);
	_passcode = base::take(other._passcode);
	_key = base::take(other._key);
	_cleansed = base::take(other._cleansed);
	return *this;
}

PasscodeDerivation::~PasscodeDerivation() {
	cleanse();
}

void PasscodeDerivation::run() {
	if (!_wrap) {
		return;
	}
	_key = DerivePasscodeKey(_passcode, _wrap->salt, _wrap->kdf);
	cleanse();
}

bool PasscodeDerivation::empty() const {
	return _passcode.isEmpty();
}

Storage::PasscodeKdf PasscodeDerivation::kdf() const {
	return _wrap ? _wrap->kdf : Storage::PasscodeKdf();
}

MTP::AuthKeyPtr PasscodeDerivation::keyFor(const PasscodeWrap &wrap) {
	const auto matched = _wrap && SameWrapKey(*_wrap, wrap);
	if (matched && _key) {
		return _key;
	} else if (_cleansed) {
		return nullptr;
	}
	return DerivePasscodeKey(_passcode, wrap.salt, wrap.kdf);
}

void PasscodeDerivation::cleanse() {
	if (!_passcode.isEmpty()) {
		OPENSSL_cleanse(_passcode.data(), _passcode.size());
	}
	_cleansed = true;
}

Domain::Domain(not_null<Main::Domain*> owner, const QString &dataName)
: _owner(owner)
, _dataName(dataName) {
}

Domain::~Domain() = default;

StartResult Domain::start(
		const QByteArray &passcode,
		const PrecomputedPasscodeKey &precomputed) {
	const auto modern = startModern(passcode, precomputed);
	if (modern == StartModernResult::Success) {
		if (_oldVersion < AppVersion || _keyFileOutdated) {
			writeAccounts();
		}
		return StartResult::Success;
	} else if (modern == StartModernResult::IncorrectPasscode) {
		return StartResult::IncorrectPasscode;
	} else if (modern == StartModernResult::KeyUnavailable) {
		return StartResult::KeyUnavailable;
	} else if (modern == StartModernResult::Failed) {
		// startModern() may have already read the local key before failing.
		_localKey = nullptr;
		_passcodeKey = nullptr;
		_passcodeKeySalt = QByteArray();
		_passcodeKeyEncrypted = QByteArray();
		_passcodeKdf = Storage::PasscodeKdf();
		_hasLocalPasscode = false;
		startFromScratch();
		return StartResult::Success;
	}
	auto legacy = std::make_unique<Main::Account>(_owner, _dataName, 0);
	const auto result = legacy->legacyStart(passcode);
	if (result == StartResult::Success) {
		_oldVersion = legacy->local().oldMapVersion();
		startWithSingleAccount(passcode, std::move(legacy));
	}
	return result;
}

StartResult Domain::start(PasscodeDerivation derived) {
	auto passcode = derived._passcode;
	derived.run();
	if (derived._wrap && !derived._key) {
		return StartResult::KeyUnavailable;
	}
	const auto precomputed = derived._wrap
		? PrecomputedPasscodeKey{
			.salt = derived._wrap->salt,
			.kdf = derived._wrap->kdf,
			.key = derived._key,
		}
		: PrecomputedPasscodeKey();
	const auto result = start(passcode, precomputed);
	if (!passcode.isEmpty()) {
		OPENSSL_cleanse(passcode.data(), passcode.size());
	}
	return result;
}

void Domain::startAdded(
		not_null<Main::Account*> account,
		std::unique_ptr<MTP::Config> config) {
	Expects(_localKey != nullptr);

	account->prepareToStartAdded(_localKey);
	account->start(std::move(config));
}

void Domain::startWithSingleAccount(
		const QByteArray &passcode,
		std::unique_ptr<Main::Account> account) {
	Expects(account != nullptr);

	if (auto localKey = account->local().peekLegacyLocalKey()) {
		_localKey = std::move(localKey);
		FreshVault::SetKey(_localKey);
		AyuSettings::attachVault();
		[[maybe_unused]] const auto encrypted = encryptLocalKey(passcode);
		account->start(nullptr);
	} else {
		generateLocalKey();
		account->start(account->prepareToStart(_localKey));
	}
	_owner->accountAddedInStorage(Main::Domain::AccountWithIndex{
		.account = std::move(account)
	});
	writeAccounts();
}

void Domain::generateLocalKey() {
	Expects(_localKey == nullptr);
	Expects(_passcodeKeySalt.isEmpty());
	Expects(_passcodeKeyEncrypted.isEmpty());

	auto pass = QByteArray(MTP::AuthKey::kSize, Qt::Uninitialized);
	base::RandomFill(pass.data(), pass.size());
	_localKey = CreateLocalKey(pass, RandomSalt());
	FreshVault::SetKey(_localKey);
	AyuSettings::attachVault();

	[[maybe_unused]] const auto encrypted = encryptLocalKey(QByteArray());
}

bool Domain::encryptLocalKey(const QByteArray &passcode) {
	const auto kdf = passcode.isEmpty()
		? Storage::PasscodeKdf()
		: _passcodeKdf;
	const auto salt = RandomSalt();
	auto key = DerivePasscodeKey(passcode, salt, kdf);
	if (!key) {
		LOG(("App Error: could not derive the passcode key."));
		return false;
	}
	applyPasscodeKey(passcode, salt, kdf, std::move(key));
	return true;
}

void Domain::applyPasscodeKey(
		const QByteArray &passcode,
		const QByteArray &salt,
		const Storage::PasscodeKdf &kdf,
		MTP::AuthKeyPtr key) {
	Expects(key != nullptr);

	_passcodeKdf = passcode.isEmpty() ? Storage::PasscodeKdf() : kdf;
	_passcodeKeySalt = salt;
	_passcodeKey = std::move(key);

	EncryptedDescriptor passKeyData(MTP::AuthKey::kSize);
	_localKey->write(passKeyData.stream);
	_passcodeKeyEncrypted = PrepareEncrypted(passKeyData, _passcodeKey);
	_hasLocalPasscode = !passcode.isEmpty();
	_openKeyVerified = passcode.isEmpty();
	_keptWrap = std::nullopt;
	++_keyGeneration;
}

Domain::StartModernResult Domain::startModern(
		const QByteArray &passcode,
		const PrecomputedPasscodeKey &precomputed) {
	const auto name = ComputeKeyName(_dataName);

	FileReadDescriptor keyData;
	if (!ReadFile(keyData, name, BaseGlobalPath())) {
		return StartModernResult::Empty;
	}
	LOG(("App Info: reading accounts info..."));

	auto file = KeyFile();
	const auto read = ReadKeyFile(keyData.stream, file);
	if (read == ReadKeyFileResult::Failed) {
		return StartModernResult::Failed;
	} else if (read == ReadKeyFileResult::UnknownKdf) {
		// WHY: an unknown KDF must neither wipe the data like a broken file
		// does nor count as a wrong passcode.
		LOG(("App Error: unknown passcode KDF in info file."));
		return StartModernResult::KeyUnavailable;
	}
	const auto openWrap = WrapToOpen(file, false);
	constexpr auto kOpenWrapSize = 16
		+ ((sizeof(uint32) + MTP::AuthKey::kSize + 15) / 16) * 16;
	auto openKey = (openWrap
		&& openWrap->keyEncrypted.size() == kOpenWrapSize)
		? DerivePasscodeKey(
			QByteArray(),
			openWrap->salt,
			openWrap->kdf)
		: nullptr;
	auto openLocalKey = openKey
		? UnwrapLocalKey(openWrap->keyEncrypted, openKey)
		: nullptr;
	auto openInfo = EncryptedDescriptor();
	const auto openVerified = openLocalKey
		&& DecryptLocal(openInfo, file.infoEncrypted, openLocalKey);
	const auto useOpenWrap = openVerified
		&& (passcode.isEmpty() || file.wrapped);
	const auto wrap = useOpenWrap
		? openWrap
		: WrapToOpen(file, !passcode.isEmpty());
	if (!wrap) {
		LOG(("App Info: no passcode wrap to open the local key with."));
		return StartModernResult::IncorrectPasscode;
	}
	_passcodeKey = useOpenWrap
		? std::move(openKey)
		: (precomputed.matches(wrap->salt, wrap->kdf)
			? precomputed.key
			: DerivePasscodeKey(passcode, wrap->salt, wrap->kdf));
	if (!_passcodeKey) {
		LOG(("App Error: could not derive the passcode key."));
		return StartModernResult::KeyUnavailable;
	}

	EncryptedDescriptor keyInnerData, info;
	if (!DecryptLocal(keyInnerData, wrap->keyEncrypted, _passcodeKey)) {
		LOG(("App Info: could not decrypt pass-protected key from info file, "
			"maybe bad password..."));
		return StartModernResult::IncorrectPasscode;
	}
	auto key = Serialize::read<MTP::AuthKey::Data>(keyInnerData.stream);
	if (keyInnerData.stream.status() != QDataStream::Ok
		|| !keyInnerData.stream.atEnd()) {
		LOG(("App Error: could not read pass-protected key from info file"));
		return StartModernResult::Failed;
	}
	_localKey = std::make_shared<MTP::AuthKey>(key);
	FreshVault::SetKey(_localKey);
	AyuSettings::attachVault();

	_passcodeKeyEncrypted = wrap->keyEncrypted;
	_passcodeKeySalt = wrap->salt;
	_passcodeKdf = wrap->kdf;
	_hasLocalPasscode = !useOpenWrap && !passcode.isEmpty();
	_keyGeneration = file.generation;
	_keptWrap = useOpenWrap ? file.wrap : std::nullopt;
	_openKeyVerified = useOpenWrap;
	_keyFileOutdated = !file.wrapped
		&& (_passcodeKdf.type != PasscodeKdfType::Pbkdf2);

	if (!DecryptLocal(info, file.infoEncrypted, _localKey)) {
		LOG(("App Error: could not decrypt info."));
		return StartModernResult::Failed;
	}
	LOG(("App Info: reading encrypted info..."));
	auto count = qint32();
	info.stream >> count;
	if (count <= 0 || count > Main::Domain::kPremiumMaxAccounts) {
		LOG(("App Error: bad accounts count: %1").arg(count));
		return StartModernResult::Failed;
	}

	_oldVersion = keyData.version;

	auto tried = base::flat_set<int>();
	auto sessions = base::flat_set<uint64>();
	auto active = 0;
	for (auto i = 0; i != count; ++i) {
		auto index = qint32();
		info.stream >> index;
		if (index >= 0
			&& index < Main::Domain::kPremiumMaxAccounts
			&& tried.emplace(index).second) {
			auto account = std::make_unique<Main::Account>(
				_owner,
				_dataName,
				index);
			auto config = account->prepareToStart(_localKey);
			const auto sessionId = account->willHaveSessionUniqueId(
				config.get());
			if (!sessions.contains(sessionId)
				&& (sessionId != 0 || (sessions.empty() && i + 1 == count))) {
				if (sessions.empty()) {
					active = index;
				}
				account->start(std::move(config));
				_owner->accountAddedInStorage({
					.index = index,
					.account = std::move(account)
				});
				sessions.emplace(sessionId);
			}
		}
	}
	if (sessions.empty()) {
		LOG(("App Error: no accounts read."));
		return StartModernResult::Failed;
	}

	if (!info.stream.atEnd()) {
		info.stream >> active;
	}
	_owner->activateFromStorage(active);

	Ensures(!sessions.empty());
	return StartModernResult::Success;
}

void Domain::writeAccounts() {
	Expects(!_owner->accounts().empty());

	if (!writeKeyData(false)) {
		LOG(("App Error: could not queue the accounts key file."));
	}
}

bool Domain::writeKeyData(bool sync) {
	if (!_localKey || _owner->accounts().empty()) {
		return false;
	}
	const auto path = BaseGlobalPath();
	if (!QDir().exists(path) && !QDir().mkpath(path)) {
		return false;
	}

	// WHY: Telegram Desktop 7.3 rejects a PBKDF2 wrap, while it reads
	// the three blobs alone as a file of its older versions.
	const auto wrapped = _hasLocalPasscode
		&& (_passcodeKdf.type != PasscodeKdfType::Pbkdf2);
	FileWriteDescriptor key(ComputeKeyName(_dataName), path, sync);
	key.writeData(wrapped ? RandomSalt() : _passcodeKeySalt);
	key.writeData(wrapped ? QByteArray() : _passcodeKeyEncrypted);

	const auto &list = _owner->accounts();

	auto keySize = sizeof(qint32) + sizeof(qint32) * list.size();

	EncryptedDescriptor keyData(keySize);
	keyData.stream << qint32(list.size());
	for (const auto &[index, account] : list) {
		keyData.stream << qint32(index);
	}
	keyData.stream << qint32(_owner->activeForStorage());
	key.writeEncrypted(keyData, _localKey);

	if (wrapped) {
		key.writeData(SerializeWrappedTrailer(_keyGeneration, {
			.kdf = _passcodeKdf,
			.salt = _passcodeKeySalt,
			.keyEncrypted = _passcodeKeyEncrypted,
		}));
	} else if (_keptWrap) {
		key.writeData(SerializeWrappedTrailer(_keyGeneration, *_keptWrap));
	}
	const auto written = key.finish();
	if (written) {
		_keyFileOutdated = false;
	}
	return written;
}

bool Domain::writeKeyDataChecked() {
	const auto written = writeKeyData(true);
	if (!written) {
		LOG(("App Error: could not synchronously write the accounts key file."));
	}
	return written;
}

void Domain::startFromScratch() {
	_owner->walletKeyring().clear();
	if (!removeWalletKeyring()) {
		LOG(("Wallet Error: could not remove the discarded device keyring."));
	}
	Tgw::EraseDomainStorage(_owner, _dataName);
	FreshVault::SetKey(nullptr);
	_localKey = nullptr;
	_passcodeKey = nullptr;
	_passcodeKeySalt = QByteArray();
	_passcodeKeyEncrypted = QByteArray();
	_passcodeKdf = Storage::PasscodeKdf();
	_keptWrap.reset();
	_hasLocalPasscode = false;
	_openKeyVerified = false;
	_verificationNonce = 0;
	startWithSingleAccount(
		QByteArray(),
		std::make_unique<Main::Account>(_owner, _dataName, 0));
}

bool Domain::syncAndVerifyLocalKey() const {
	if (!_localKey || !_passcodeKey) {
		return false;
	}
	Sync();
	auto disk = FileReadDescriptor();
	if (!ReadFile(disk, ComputeKeyName(_dataName), BaseGlobalPath())) {
		return false;
	}
	auto file = KeyFile();
	if (ReadKeyFile(disk.stream, file) != ReadKeyFileResult::Success) {
		return false;
	}
	const auto wrap = WrapToOpen(file, _hasLocalPasscode);
	if (!wrap || wrap->salt != _passcodeKeySalt) {
		return false;
	}
	EncryptedDescriptor inner;
	if (!DecryptLocal(inner, wrap->keyEncrypted, _passcodeKey)) {
		return false;
	}
	const auto data = Serialize::read<MTP::AuthKey::Data>(inner.stream);
	if (!CheckStreamStatus(inner.stream) || !inner.stream.atEnd()) {
		return false;
	}
	const auto persisted = MTP::AuthKey(data);
	if (!persisted.equals(_localKey)) {
		return false;
	}
	EncryptedDescriptor info;
	if (!DecryptLocal(info, file.infoEncrypted, _localKey)) {
		return false;
	}
	auto count = qint32();
	info.stream >> count;
	if (count <= 0 || count > Main::Domain::kPremiumMaxAccounts) {
		return false;
	}
	auto foundAccount = false;
	for (auto i = 0; i != count; ++i) {
		auto index = qint32();
		info.stream >> index;
		if (index < 0 || index >= Main::Domain::kPremiumMaxAccounts) {
			return false;
		}
		for (const auto &account : _owner->accounts()) {
			if (account.index == index) {
				foundAccount = true;
			}
		}
	}
	if (!info.stream.atEnd()) {
		auto active = qint32();
		info.stream >> active;
	}
	return foundAccount
		&& CheckStreamStatus(info.stream)
		&& info.stream.atEnd();
}

WalletEngineValue Domain::readWalletKeyring() const {
	using State = WalletEngineValue::State;
	const auto name = ComputeWalletKeyringName(_dataName);
	const auto path = BaseGlobalPath();
	const auto base = path + name;
	if (!QFileInfo::exists(base + 's')
		&& !QFileInfo::exists(base + '0')
		&& !QFileInfo::exists(base + '1')) {
		return { .state = State::Absent };
	} else if (!_localKey) {
		return { .state = State::Broken };
	}
	auto file = FileReadDescriptor();
	if (!ReadEncryptedFile(file, name, path, _localKey)) {
		return { .state = State::Broken };
	}
	auto bytes = QByteArray();
	file.stream >> bytes;
	if (!CheckStreamStatus(file.stream) || !file.stream.atEnd()) {
		return { .state = State::Broken };
	}
	return { .state = State::Read, .bytes = std::move(bytes) };
}

bool Domain::writeWalletKeyring(const QByteArray &bytes) const {
	Expects(_localKey != nullptr);

	const auto path = BaseGlobalPath();
	if (!QDir().exists(path) && !QDir().mkpath(path)) {
		return false;
	}
	auto data = EncryptedDescriptor(Serialize::bytearraySize(bytes));
	data.stream << bytes;
	FileWriteDescriptor file(ComputeWalletKeyringName(_dataName), path, true);
	file.writeEncrypted(data, _localKey);
	const auto written = file.finish();
	if (!written) {
		LOG(("Wallet Error: could not write the device keyring."));
	}
	return written;
}

bool Domain::removeWalletKeyring() {
	const auto base = BaseGlobalPath() + ComputeWalletKeyringName(_dataName);
	auto result = true;
	for (const auto suffix : { 's', '0', '1' }) {
		const auto path = base + suffix;
		if (QFileInfo::exists(path) && !QFile::remove(path)) {
			result = false;
		}
	}
	return result;
}

std::optional<PasscodeWrap> Domain::wrapToOpen() const {
	if (_hasLocalPasscode) {
		return PasscodeWrap{
			_passcodeKdf,
			_passcodeKeySalt,
			_passcodeKeyEncrypted
		};
	} else if (_keptWrap) {
		return _keptWrap;
	} else if (_localKey && !_passcodeKeySalt.isEmpty()) {
		return PasscodeWrap{
			_passcodeKdf,
			_passcodeKeySalt,
			_passcodeKeyEncrypted
		};
	}
	auto file = FileReadDescriptor();
	if (!ReadFile(file, ComputeKeyName(_dataName), BaseGlobalPath())) {
		return std::nullopt;
	}
	auto parsed = KeyFile();
	if (ReadKeyFile(file.stream, parsed) != ReadKeyFileResult::Success) {
		return std::nullopt;
	}
	return WrapToOpen(parsed, true);
}

PasscodeDerivation Domain::prepareOpen(const QByteArray &passcode) const {
	return PasscodeDerivation(wrapToOpen(), passcode);
}

PasscodeDerivation Domain::prepareNewWrap(const QByteArray &passcode) const {
	return prepareNewWrap(passcode, CurrentDefaultPasscodeKdf());
}

PasscodeDerivation Domain::prepareNewWrap(
		const QByteArray &passcode,
		const Storage::PasscodeKdf &kdf) const {
	return PasscodeDerivation(
		PasscodeWrap{
			passcode.isEmpty() ? Storage::PasscodeKdf() : kdf,
			RandomSalt(),
			QByteArray()
		},
		passcode);
}

bool Domain::checkPasscode(PasscodeDerivation derived) const {
	Expects(_localKey != nullptr);

	const auto wrap = wrapToOpen();
	if (!wrap) {
		return false;
	}
	const auto key = derived.keyFor(*wrap);
	return key && WrapOpensLocalKey(wrap->keyEncrypted, key, _localKey);
}

std::optional<PasscodeVerification> Domain::verifyPasscode(
		const QByteArray &passcode) {
	return verifyPasscode(prepareOpen(passcode));
}

std::optional<PasscodeVerification> Domain::verifyPasscode(
		PasscodeDerivation derived) {
	if (!checkPasscode(std::move(derived))) {
		return std::nullopt;
	}
	auto nonce = quint64();
	while (!nonce) {
		nonce = base::RandomValue<quint64>();
	}
	_verificationNonce = nonce;
	return PasscodeVerification(nonce);
}

bool Domain::accepts(PasscodeVerification verification) const {
	return _verificationNonce
		&& (verification._nonce == _verificationNonce);
}

bool Domain::wrapOnDiskOpensLocalKey(
		const PasscodeWrap &wrap,
		const MTP::AuthKeyPtr &wrapKey) const {
	Expects(_localKey != nullptr);
	Expects(wrapKey != nullptr);

	auto file = FileReadDescriptor();
	if (!ReadFile(file, ComputeKeyName(_dataName), BaseGlobalPath())) {
		return false;
	}
	auto parsed = KeyFile();
	if (ReadKeyFile(file.stream, parsed) != ReadKeyFileResult::Success) {
		return false;
	}
	const auto stored = (parsed.wrapped && parsed.wrap)
		? parsed.wrap
		: std::optional<PasscodeWrap>(PasscodeWrap{
			parsed.kdf,
			parsed.salt,
			parsed.keyEncrypted
		});
	return stored
		&& SameWrapKey(*stored, wrap)
		&& (stored->keyEncrypted == wrap.keyEncrypted)
		&& WrapOpensLocalKey(stored->keyEncrypted, wrapKey, _localKey);
}

SetPasscodeResult Domain::installPasscode(
		PasscodeDerivation &derived,
		bool keepOpenWrap,
		Fn<bool()> commitDependent) {
	if (!_localKey || !derived._wrap || derived.empty()) {
		return SetPasscodeResult::Failed;
	}
	auto staged = *derived._wrap;
	const auto wrapKey = derived.keyFor(staged);
	if (!wrapKey) {
		return SetPasscodeResult::Failed;
	}
	staged.keyEncrypted = WrapLocalKey(_localKey, wrapKey);
	if (staged.keyEncrypted.isEmpty()
		|| !WrapOpensLocalKey(staged.keyEncrypted, wrapKey, _localKey)) {
		return SetPasscodeResult::Failed;
	}

	const auto oldPasscodeKey = _passcodeKey;
	const auto oldPasscodeKeySalt = _passcodeKeySalt;
	const auto oldPasscodeKeyEncrypted = _passcodeKeyEncrypted;
	const auto oldPasscodeKdf = _passcodeKdf;
	const auto oldGeneration = _keyGeneration;
	const auto oldKeptWrap = _keptWrap;
	const auto oldHasLocalPasscode = _hasLocalPasscode;
	const auto oldOpenKeyVerified = _openKeyVerified;
	const auto oldKeyFileOutdated = _keyFileOutdated;
	if (keepOpenWrap) {
		_keptWrap = staged;
		_hasLocalPasscode = false;
	} else {
		_passcodeKey = wrapKey;
		_passcodeKeySalt = staged.salt;
		_passcodeKeyEncrypted = staged.keyEncrypted;
		_passcodeKdf = staged.kdf;
		_keptWrap = std::nullopt;
		_hasLocalPasscode = true;
		_openKeyVerified = false;
	}
	++_keyGeneration;
	const auto restore = [&] {
		_passcodeKey = oldPasscodeKey;
		_passcodeKeySalt = oldPasscodeKeySalt;
		_passcodeKeyEncrypted = oldPasscodeKeyEncrypted;
		_passcodeKdf = oldPasscodeKdf;
		_keyGeneration = oldGeneration;
		_keptWrap = oldKeptWrap;
		_hasLocalPasscode = oldHasLocalPasscode;
		_openKeyVerified = oldOpenKeyVerified;
		_keyFileOutdated = oldKeyFileOutdated;
	};
	auto committed = false;
	const auto rollback = gsl::finally([&] {
		if (!committed) {
			restore();
		}
	});
	if (!writeKeyDataChecked()) {
		return SetPasscodeResult::Failed;
	}
	if (!wrapOnDiskOpensLocalKey(staged, wrapKey)) {
		restore();
		committed = true;
		if (!writeKeyDataChecked()) {
			LOG(("App Error: could not restore the previous passcode wrap."));
			return SetPasscodeResult::CommitFailed;
		}
		return SetPasscodeResult::Failed;
	}
	if (commitDependent && !commitDependent()) {
		restore();
		committed = true;
		if (!writeKeyDataChecked()) {
			LOG(("App Error: could not restore the previous passcode wrap."));
			return SetPasscodeResult::CommitFailed;
		}
		return SetPasscodeResult::Failed;
	}
	committed = true;
	_verificationNonce = 0;
	finishPasscodeChange();
	return SetPasscodeResult::Success;
}

SetPasscodeResult Domain::setPasscode(
		PasscodeDerivation derived,
		PasscodeVerification verification) {
	return setPasscode(
		std::move(derived),
		verification,
		nullptr);
}

SetPasscodeResult Domain::setPasscode(
		PasscodeDerivation derived,
		PasscodeVerification verification,
		Fn<bool()> commitDependent) {
	const auto hasPasscode = this->hasPasscode();
	const auto singleUse = gsl::finally([&] { _verificationNonce = 0; });
	if (hasPasscode && !accepts(verification)) {
		return SetPasscodeResult::NeedsVerification;
	}
	return installPasscode(
		derived,
		!_hasLocalPasscode && _keptWrap.has_value(),
		std::move(commitDependent));
}

SetPasscodeResult Domain::setPasscode(
		const QByteArray &passcode,
		PasscodeVerification verification) {
	if (!passcode.isEmpty()) {
		return setPasscode(prepareNewWrap(passcode), verification);
	}
	const auto singleUse = gsl::finally([&] { _verificationNonce = 0; });
	if (!hasPasscode()) {
		return SetPasscodeResult::Success;
	} else if (!accepts(verification)) {
		return SetPasscodeResult::NeedsVerification;
	}
	return clearPasscodeWrap()
		? SetPasscodeResult::Success
		: SetPasscodeResult::Failed;
}

SetPasscodeResult Domain::createPasscodeWithoutAppLock(
		PasscodeDerivation derived) {
	const auto singleUse = gsl::finally([&] { _verificationNonce = 0; });
	if (_hasLocalPasscode || hasPasscode()) {
		return SetPasscodeResult::NeedsVerification;
	} else if (!_openKeyVerified || !_localKey) {
		return SetPasscodeResult::Failed;
	}
	return installPasscode(derived, true);
}

SetPasscodeResult Domain::setAppLockEnabled(
		bool enabled,
		PasscodeVerification verification) {
	const auto singleUse = gsl::finally([&] { _verificationNonce = 0; });
	if (enabled == _hasLocalPasscode) {
		return SetPasscodeResult::Success;
	} else if (enabled && !_keptWrap) {
		return SetPasscodeResult::NeedsVerification;
	} else if (!enabled && hasPasscode() && !accepts(verification)) {
		return SetPasscodeResult::NeedsVerification;
	} else if (!_localKey) {
		return SetPasscodeResult::Failed;
	}

	const auto oldPasscodeKey = _passcodeKey;
	const auto oldPasscodeKeySalt = _passcodeKeySalt;
	const auto oldPasscodeKeyEncrypted = _passcodeKeyEncrypted;
	const auto oldPasscodeKdf = _passcodeKdf;
	const auto oldGeneration = _keyGeneration;
	const auto oldKeptWrap = _keptWrap;
	const auto oldHasLocalPasscode = _hasLocalPasscode;
	const auto oldOpenKeyVerified = _openKeyVerified;
	const auto oldKeyFileOutdated = _keyFileOutdated;
	const auto restore = [&] {
		_passcodeKey = oldPasscodeKey;
		_passcodeKeySalt = oldPasscodeKeySalt;
		_passcodeKeyEncrypted = oldPasscodeKeyEncrypted;
		_passcodeKdf = oldPasscodeKdf;
		_keyGeneration = oldGeneration;
		_keptWrap = oldKeptWrap;
		_hasLocalPasscode = oldHasLocalPasscode;
		_openKeyVerified = oldOpenKeyVerified;
		_keyFileOutdated = oldKeyFileOutdated;
	};
	auto committed = false;
	const auto rollback = gsl::finally([&] {
		if (committed) {
			return;
		}
		restore();
	});
	if (enabled) {
		_passcodeKey = nullptr;
		_passcodeKeySalt = _keptWrap->salt;
		_passcodeKeyEncrypted = _keptWrap->keyEncrypted;
		_passcodeKdf = _keptWrap->kdf;
		_keptWrap = std::nullopt;
		_hasLocalPasscode = true;
		_openKeyVerified = false;
	} else {
		_keptWrap = PasscodeWrap{
			_passcodeKdf,
			_passcodeKeySalt,
			_passcodeKeyEncrypted
		};
		_passcodeKeySalt = RandomSalt();
		_passcodeKdf = Storage::PasscodeKdf();
		_passcodeKey = DerivePasscodeKey(
			QByteArray(),
			_passcodeKeySalt,
			_passcodeKdf);
		if (!_passcodeKey) {
			return SetPasscodeResult::Failed;
		}
		_passcodeKeyEncrypted = WrapLocalKey(_localKey, _passcodeKey);
		_hasLocalPasscode = false;
		_openKeyVerified = true;
	}
	++_keyGeneration;
	if (_passcodeKeyEncrypted.isEmpty() || !writeKeyDataChecked()) {
		return SetPasscodeResult::Failed;
	}
	committed = true;
	finishPasscodeChange();
	return SetPasscodeResult::Success;
}

bool Domain::clearPasscodeWrap() {
	if (!_localKey) {
		return false;
	}
	const auto oldPasscodeKey = _passcodeKey;
	const auto oldPasscodeKeySalt = _passcodeKeySalt;
	const auto oldPasscodeKeyEncrypted = _passcodeKeyEncrypted;
	const auto oldPasscodeKdf = _passcodeKdf;
	const auto oldGeneration = _keyGeneration;
	const auto oldKeptWrap = _keptWrap;
	const auto oldHasLocalPasscode = _hasLocalPasscode;
	const auto oldOpenKeyVerified = _openKeyVerified;
	const auto oldKeyFileOutdated = _keyFileOutdated;
	const auto restore = [&] {
		_passcodeKey = oldPasscodeKey;
		_passcodeKeySalt = oldPasscodeKeySalt;
		_passcodeKeyEncrypted = oldPasscodeKeyEncrypted;
		_passcodeKdf = oldPasscodeKdf;
		_keyGeneration = oldGeneration;
		_keptWrap = oldKeptWrap;
		_hasLocalPasscode = oldHasLocalPasscode;
		_openKeyVerified = oldOpenKeyVerified;
		_keyFileOutdated = oldKeyFileOutdated;
	};
	auto committed = false;
	const auto rollback = gsl::finally([&] {
		if (committed) {
			return;
		}
		restore();
	});
	_passcodeKeySalt = RandomSalt();
	_passcodeKdf = Storage::PasscodeKdf();
	_passcodeKey = DerivePasscodeKey(
		QByteArray(),
		_passcodeKeySalt,
		_passcodeKdf);
	if (!_passcodeKey) {
		return false;
	}
	_passcodeKeyEncrypted = WrapLocalKey(_localKey, _passcodeKey);
	_keptWrap = std::nullopt;
	_hasLocalPasscode = false;
	_openKeyVerified = true;
	++_keyGeneration;
	if (_passcodeKeyEncrypted.isEmpty() || !writeKeyDataChecked()) {
		return false;
	}
	if (!FreshFakePasscode::RealPasscodeChanged(QByteArray())) {
		restore();
		committed = true;
		if (!writeKeyDataChecked()) {
			LOG(("App Error: could not restore the previous passcode wrap."));
		}
		return false;
	}
	committed = true;
	_verificationNonce = 0;
	finishPasscodeChange();
	return true;
}

void Domain::clearPasscodeAfterReset() {
	[[maybe_unused]] const auto cleared = clearPasscodeWrap();
}

bool Domain::checkPasscode(const QByteArray &passcode) const {
	return checkPasscodeResult(passcode) == PasscodeCheck::Correct;
}

PasscodeCheck Domain::checkPasscodeResult(const QByteArray &passcode) const {
	const auto input = passcodeKdfInput();
	if (!input) {
		return PasscodeCheck::Failed;
	}
	return checkPasscodeKey({
		.salt = input->salt,
		.kdf = input->kdf,
		.key = DerivePasscodeKey(passcode, input->salt, input->kdf),
	});
}

PasscodeCheck Domain::checkPasscodeKey(
		const PrecomputedPasscodeKey &precomputed) const {
	if (!precomputed.key) {
		return PasscodeCheck::Failed;
	}
	const auto wrap = wrapToOpen();
	if (!wrap || !precomputed.matches(wrap->salt, wrap->kdf)) {
		return PasscodeCheck::Wrong;
	}
	return _localKey
		&& WrapOpensLocalKey(wrap->keyEncrypted, precomputed.key, _localKey)
		? PasscodeCheck::Correct
		: PasscodeCheck::Wrong;
}

bool Domain::setPasscode(const QByteArray &passcode) {
	Expects(!_passcodeKeySalt.isEmpty());
	Expects(_localKey != nullptr);

	const auto oldPasscodeKey = _passcodeKey;
	const auto oldPasscodeKeySalt = _passcodeKeySalt;
	const auto oldPasscodeKeyEncrypted = _passcodeKeyEncrypted;
	const auto oldPasscodeKdf = _passcodeKdf;
	const auto oldGeneration = _keyGeneration;
	const auto oldKeptWrap = _keptWrap;
	const auto oldHasLocalPasscode = _hasLocalPasscode;
	const auto oldOpenKeyVerified = _openKeyVerified;
	const auto oldKeyFileOutdated = _keyFileOutdated;
	const auto restore = [&] {
		_passcodeKey = oldPasscodeKey;
		_passcodeKeySalt = oldPasscodeKeySalt;
		_passcodeKeyEncrypted = oldPasscodeKeyEncrypted;
		_passcodeKdf = oldPasscodeKdf;
		_keyGeneration = oldGeneration;
		_keptWrap = oldKeptWrap;
		_hasLocalPasscode = oldHasLocalPasscode;
		_openKeyVerified = oldOpenKeyVerified;
		_keyFileOutdated = oldKeyFileOutdated;
	};
	auto committed = false;
	const auto rollback = gsl::finally([&] {
		if (!committed) {
			restore();
		}
	});
	if (!encryptLocalKey(passcode) || !writeKeyDataChecked()) {
		return false;
	}
	const auto wrap = wrapToOpen();
	if (!wrap || !wrapOnDiskOpensLocalKey(*wrap, _passcodeKey)) {
		restore();
		committed = true;
		if (!writeKeyDataChecked()) {
			LOG(("App Error: could not restore the previous passcode wrap."));
		}
		return false;
	}
	if (!FreshFakePasscode::RealPasscodeChanged(passcode)) {
		restore();
		committed = true;
		if (!writeKeyDataChecked()) {
			LOG(("App Error: could not restore the previous passcode wrap."));
		}
		return false;
	}
	committed = true;
	finishPasscodeChange();
	return true;
}

void Domain::finishPasscodeChange() {
	_passcodeKeyChanged.fire({});
}

void Domain::setPasscodeAsync(
		const QByteArray &passcode,
		const Storage::PasscodeKdf &kdf,
		Fn<void(bool)> done) {
	Expects(_localKey != nullptr);

	const auto useKdf = passcode.isEmpty()
		? Storage::PasscodeKdf()
		: kdf;
	const auto salt = RandomSalt();
	auto fake = std::make_shared<FreshFakePasscode::RebuildTask>(
		FreshFakePasscode::PrepareRebuild(passcode, useKdf));
	crl::async([=, weak = base::make_weak(this)] {
		auto key = DerivePasscodeKey(passcode, salt, useKdf);
		if (key) {
			FreshFakePasscode::ComputeRebuild(*fake);
		}
		crl::on_main([=, key = std::move(key)]() mutable {
			const auto strong = weak.get();
			if (!strong || !key || !fake->ok) {
				done(false);
				return;
			}
			const auto oldPasscodeKey = strong->_passcodeKey;
			const auto oldPasscodeKeySalt = strong->_passcodeKeySalt;
			const auto oldPasscodeKeyEncrypted = strong->_passcodeKeyEncrypted;
			const auto oldPasscodeKdf = strong->_passcodeKdf;
			const auto oldGeneration = strong->_keyGeneration;
			const auto oldKeptWrap = strong->_keptWrap;
			const auto oldHasLocalPasscode = strong->_hasLocalPasscode;
			const auto oldOpenKeyVerified = strong->_openKeyVerified;
			const auto oldKeyFileOutdated = strong->_keyFileOutdated;
			const auto restore = [&] {
				strong->_passcodeKey = oldPasscodeKey;
				strong->_passcodeKeySalt = oldPasscodeKeySalt;
				strong->_passcodeKeyEncrypted = oldPasscodeKeyEncrypted;
				strong->_passcodeKdf = oldPasscodeKdf;
				strong->_keyGeneration = oldGeneration;
				strong->_keptWrap = oldKeptWrap;
				strong->_hasLocalPasscode = oldHasLocalPasscode;
				strong->_openKeyVerified = oldOpenKeyVerified;
				strong->_keyFileOutdated = oldKeyFileOutdated;
			};
			strong->applyPasscodeKey(passcode, salt, useKdf, std::move(key));
			if (!strong->writeKeyDataChecked()) {
				restore();
				done(false);
				return;
			}
			const auto wrap = strong->wrapToOpen();
			if (!wrap
				|| !strong->wrapOnDiskOpensLocalKey(*wrap, strong->_passcodeKey)) {
				restore();
				if (!strong->writeKeyDataChecked()) {
					LOG(("App Error: could not restore the previous passcode wrap."));
				}
				done(false);
				return;
			}
			if (!FreshFakePasscode::ApplyRebuild(*fake)) {
				LOG(("App Error: could not persist rebuilt fake passcodes."));
				restore();
				if (!strong->writeKeyDataChecked()) {
					LOG(("App Error: could not restore the previous passcode wrap."));
				}
				done(false);
				return;
			}
			strong->finishPasscodeChange();
			done(true);
		});
	});
}

auto Domain::passcodeKdfInput() const -> std::optional<PasscodeKdfInput> {
	if (_localKey) {
		if (const auto wrap = wrapToOpen()) {
			return PasscodeKdfInput{ wrap->salt, wrap->kdf };
		}
		return std::nullopt;
	}
	FileReadDescriptor keyData;
	if (!ReadFile(keyData, ComputeKeyName(_dataName), BaseGlobalPath())) {
		return std::nullopt;
	}
	auto file = KeyFile();
	if (ReadKeyFile(keyData.stream, file) != ReadKeyFileResult::Success) {
		return std::nullopt;
	}
	const auto wrap = WrapToOpen(file, true);
	if (!wrap) {
		return std::nullopt;
	}
	return PasscodeKdfInput{ wrap->salt, wrap->kdf };
}

int Domain::oldVersion() const {
	return _oldVersion;
}

void Domain::clearOldVersion() {
	_oldVersion = 0;
}

rpl::producer<> Domain::localPasscodeChanged() const {
	return _passcodeKeyChanged.events();
}

bool Domain::hasLocalPasscode() const {
	return _hasLocalPasscode;
}

bool Domain::hasPasscode() const {
	return _hasLocalPasscode || _keptWrap.has_value();
}

bool Domain::appLockEnabled() const {
	return _hasLocalPasscode;
}

} // namespace Storage
