#include "fgpl/ipc.h"

#include <sys/socket.h>
#include <unistd.h>

#include <cstdio>

namespace {

using namespace fgpl;

auto failures = 0;

void Check(bool condition, const char *name) {
	if (condition) {
		std::printf("ok: %s\n", name);
	} else {
		std::fprintf(stderr, "failed: %s\n", name);
		++failures;
	}
}

[[nodiscard]] bool Pair(int (&sockets)[2], const char *name) {
	const auto ok = socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0;
	Check(ok, name);
	return ok;
}

void TestRoundTripAndWriteLimit() {
	int sockets[2] = {};
	if (!Pair(sockets, "round-trip socket pair created")) {
		return;
	}
	const auto message = cbor::Value::FromMap({
		{ "type", cbor::Value::FromText("synthetic.test") },
		{ "id", cbor::Value::FromInt(42) },
	});
	const auto written = ipc::WriteFrame(sockets[0], message, 1024);
	const auto read = ipc::ReadFrame(sockets[1], ipc::StrictLimits(), 1024, 1000);
	Check(written.ok() && read.ok() && read.value() == message,
		"framed CBOR round-trip");
	const auto oversized = ipc::WriteFrame(sockets[0], message, 1);
	Check(!oversized.ok() && oversized.error() == ipc::IoError::TooLarge,
		"writer rejects a frame above its byte limit");
	close(sockets[0]);
	close(sockets[1]);
}

void TestReadLimitsAndMalformedFrames() {
	int sockets[2] = {};
	if (!Pair(sockets, "oversize socket pair created")) {
		return;
	}
	const uint8_t header[4] = { 0, 0, 0, 2 };
	Check(write(sockets[0], header, sizeof(header)) == sizeof(header),
		"oversize header written");
	const auto oversized = ipc::ReadFrame(sockets[1], ipc::StrictLimits(), 1, 1000);
	Check(!oversized.ok() && oversized.error() == ipc::IoError::TooLarge,
		"reader rejects a declared length above its byte limit");
	close(sockets[0]);
	close(sockets[1]);

	if (!Pair(sockets, "malformed socket pair created")) {
		return;
	}
	const uint8_t malformed[5] = { 0, 0, 0, 1, 0xff };
	Check(write(sockets[0], malformed, sizeof(malformed)) == sizeof(malformed),
		"malformed CBOR frame written");
	const auto badCbor = ipc::ReadFrame(sockets[1], ipc::StrictLimits(), 16, 1000);
	Check(!badCbor.ok() && badCbor.error() == ipc::IoError::Malformed,
		"reader rejects malformed CBOR");
	close(sockets[0]);
	close(sockets[1]);

	if (!Pair(sockets, "truncated socket pair created")) {
		return;
	}
	const uint8_t partial[5] = { 0, 0, 0, 2, 0x01 };
	Check(write(sockets[0], partial, sizeof(partial)) == sizeof(partial),
		"partial frame written");
	shutdown(sockets[0], SHUT_WR);
	const auto truncated = ipc::ReadFrame(sockets[1], ipc::StrictLimits(), 16, 1000);
	Check(!truncated.ok() && truncated.error() == ipc::IoError::Failed,
		"reader rejects a frame truncated after its header");
	close(sockets[0]);
	close(sockets[1]);
}

} // namespace

int main() {
	TestRoundTripAndWriteLimit();
	TestReadLimitsAndMalformedFrames();
	std::printf("IPC RESULT: %d\n", failures);
	return failures ? 1 : 0;
}
