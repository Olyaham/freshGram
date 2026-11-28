/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include "base/weak_ptr.h"
#include "storage/details/storage_passcode_kdf.h"

namespace MTP {
class Config;
class AuthKey;
using AuthKeyPtr = std::shared_ptr<AuthKey>;
} // namespace MTP

namespace Main {
class Account;
class Domain;
} // namespace Main

namespace Storage {

struct WalletEngineValue;

struct PasscodeWrap {
	PasscodeKdf kdf;
	QByteArray salt;
	QByteArray keyEncrypted;
};

class PasscodeDerivation final {
public:
	PasscodeDerivation(PasscodeDerivation &&other) noexcept;
	PasscodeDerivation &operator=(PasscodeDerivation &&other) noexcept;
	~PasscodeDerivation();

	void run();
	[[nodiscard]] bool empty() const;
	[[nodiscard]] PasscodeKdf kdf() const;

private:
	friend class Domain;

	PasscodeDerivation(
		std::optional<PasscodeWrap> wrap,
		const QByteArray &passcode);

	[[nodiscard]] MTP::AuthKeyPtr keyFor(const PasscodeWrap &wrap);
	void cleanse();

	std::optional<PasscodeWrap> _wrap;
	QByteArray _passcode;
	MTP::AuthKeyPtr _key;
	bool _cleansed = false;

};

template <typename Job, typename Done>
void DeriveOnWorker(Job job, Done done) {
	crl::async([job = std::move(job), done = std::move(done)]() mutable {
		job.run();
		crl::on_main([job = std::move(job), done = std::move(done)]() mutable {
			done(std::move(job));
		});
	});
}

enum class StartResult : uchar {
	Success,
	IncorrectPasscode,
	IncorrectPasscodeLegacy,
	KeyUnavailable,
};

enum class PasscodeCheck : uchar {
	Correct,
	Wrong,
	Failed,
};

enum class SetPasscodeResult : uchar {
	Success,
	NeedsVerification,
	Failed,
	CommitFailed,
};

class PasscodeVerification final {
public:
	PasscodeVerification() = default;

private:
	friend class Domain;
	explicit PasscodeVerification(quint64 nonce);

	quint64 _nonce = 0;
};

class Domain final : public base::has_weak_ptr {
public:
	Domain(not_null<Main::Domain*> owner, const QString &dataName);
	~Domain();

	[[nodiscard]] StartResult start(
		const QByteArray &passcode,
		const PrecomputedPasscodeKey &precomputed = {});
	[[nodiscard]] StartResult start(PasscodeDerivation derived);
	void startAdded(
		not_null<Main::Account*> account,
		std::unique_ptr<MTP::Config> config);
	void writeAccounts();
	void startFromScratch();
	[[nodiscard]] bool syncAndVerifyLocalKey() const;

	[[nodiscard]] WalletEngineValue readWalletKeyring() const;
	[[nodiscard]] bool writeWalletKeyring(const QByteArray &bytes) const;
	[[nodiscard]] bool removeWalletKeyring();

	[[nodiscard]] PasscodeDerivation prepareOpen(
		const QByteArray &passcode) const;
	[[nodiscard]] PasscodeDerivation prepareNewWrap(
		const QByteArray &passcode) const;
	[[nodiscard]] PasscodeDerivation prepareNewWrap(
		const QByteArray &passcode,
		const PasscodeKdf &kdf) const;
	[[nodiscard]] bool checkPasscode(PasscodeDerivation derived) const;
	[[nodiscard]] std::optional<PasscodeVerification> verifyPasscode(
		const QByteArray &passcode);
	[[nodiscard]] std::optional<PasscodeVerification> verifyPasscode(
		PasscodeDerivation derived);
	[[nodiscard]] SetPasscodeResult setPasscode(
		PasscodeDerivation derived,
		PasscodeVerification verification);
	[[nodiscard]] SetPasscodeResult setPasscode(
		PasscodeDerivation derived,
		PasscodeVerification verification,
		Fn<bool()> commitDependent);
	[[nodiscard]] SetPasscodeResult setPasscode(
		const QByteArray &passcode,
		PasscodeVerification verification);
	[[nodiscard]] SetPasscodeResult createPasscodeWithoutAppLock(
		PasscodeDerivation derived);
	[[nodiscard]] SetPasscodeResult setAppLockEnabled(
		bool enabled,
		PasscodeVerification verification);
	void clearPasscodeAfterReset();

	[[nodiscard]] bool checkPasscode(const QByteArray &passcode) const;
	[[nodiscard]] PasscodeCheck checkPasscodeResult(
		const QByteArray &passcode) const;
	[[nodiscard]] PasscodeCheck checkPasscodeKey(
		const PrecomputedPasscodeKey &precomputed) const;
	[[nodiscard]] bool setPasscode(const QByteArray &passcode);

	// Derives the keys on a thread, nothing changes when it fails.
	void setPasscodeAsync(
		const QByteArray &passcode,
		const PasscodeKdf &kdf,
		Fn<void(bool)> done);

	struct PasscodeKdfInput {
		QByteArray salt;
		PasscodeKdf kdf;
	};
	// Reads the key file when the domain is not started yet.
	[[nodiscard]] std::optional<PasscodeKdfInput> passcodeKdfInput() const;
	[[nodiscard]] PasscodeKdf passcodeKdf() const {
		return _keptWrap ? _keptWrap->kdf : _passcodeKdf;
	}

	[[nodiscard]] int oldVersion() const;
	void clearOldVersion();

	[[nodiscard]] rpl::producer<> localPasscodeChanged() const;
	[[nodiscard]] bool hasLocalPasscode() const;
	[[nodiscard]] bool hasPasscode() const;
	[[nodiscard]] bool appLockEnabled() const;
	[[nodiscard]] MTP::AuthKeyPtr localKey() const {
		return _localKey;
	}

private:
	enum class StartModernResult {
		Success,
		IncorrectPasscode,
		KeyUnavailable,
		Failed,
		Empty,
	};

	[[nodiscard]] StartModernResult startModern(
		const QByteArray &passcode,
		const PrecomputedPasscodeKey &precomputed);
	void startWithSingleAccount(
		const QByteArray &passcode,
		std::unique_ptr<Main::Account> account);
	void generateLocalKey();
	[[nodiscard]] bool encryptLocalKey(const QByteArray &passcode);
	void applyPasscodeKey(
		const QByteArray &passcode,
		const QByteArray &salt,
		const PasscodeKdf &kdf,
		MTP::AuthKeyPtr key);
	void finishPasscodeChange();
	[[nodiscard]] std::optional<PasscodeWrap> wrapToOpen() const;
	[[nodiscard]] bool accepts(PasscodeVerification verification) const;
	[[nodiscard]] SetPasscodeResult installPasscode(
		PasscodeDerivation &derived,
		bool keepOpenWrap,
		Fn<bool()> commitDependent = nullptr);
	[[nodiscard]] bool clearPasscodeWrap();
	[[nodiscard]] bool writeKeyData(bool sync);
	[[nodiscard]] bool writeKeyDataChecked();
	[[nodiscard]] bool wrapOnDiskOpensLocalKey(
		const PasscodeWrap &wrap,
		const MTP::AuthKeyPtr &wrapKey) const;

	const not_null<Main::Domain*> _owner;
	const QString _dataName;

	MTP::AuthKeyPtr _localKey;
	MTP::AuthKeyPtr _passcodeKey;
	QByteArray _passcodeKeySalt;
	QByteArray _passcodeKeyEncrypted;
	PasscodeKdf _passcodeKdf;
	quint32 _keyGeneration = 0;
	std::optional<PasscodeWrap> _keptWrap;
	bool _keyFileOutdated = false;
	quint64 _verificationNonce = 0;
	int _oldVersion = 0;

	bool _hasLocalPasscode = false;
	bool _openKeyVerified = false;
	rpl::event_stream<> _passcodeKeyChanged;

};

} // namespace Storage
