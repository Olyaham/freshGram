/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <QtCore/QString>

namespace MTP {
class DcOptions;
} // namespace MTP

namespace Test {

// Adds the pinned, synthetic loopback server key before constructing the
// test MTP instance. It is needed because the upstream test server's RSA key
// intentionally differs from Telegram's built-in test-datacenter key.
[[nodiscard]] bool InstallLoopbackServerRsaKey(
	MTP::DcOptions &options,
	const QString &pem,
	QString &error);

} // namespace Test
