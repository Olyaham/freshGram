// This is the source code of freshGram.
#pragma once

#include "ayu/features/recognition/transcription_config.h"

#include <QtCore/QString>

namespace Main {
class Session;
} // namespace Main

class HistoryItem;

namespace AyuRecognition {

enum class LocalTranscribeStatus {
	Done,
	NoModel,
	Failed,
	Cancelled,
};

struct LocalTranscript {
	LocalTranscribeStatus status = LocalTranscribeStatus::Failed;
	QString text; // Empty if there was no speech.
	QString error;
	QString details; // For the log and the details box.
};

enum class BackendDestination {
	Server,
	Engine,
	StaticLocal,
	Plugin,
};

struct BackendRoute {
	BackendDestination destination = BackendDestination::Server;
	EngineProvider engine = EngineProvider::Telegram;
};

[[nodiscard]] BackendRoute ResolveTranscription(
	not_null<HistoryItem*> item);
[[nodiscard]] bool UsesExternalTranscription(not_null<HistoryItem*> item);
[[nodiscard]] bool UsesClientTranscription(not_null<HistoryItem*> item);
[[nodiscard]] TranscriptionConfig CurrentTranscriptionConfig(EngineProvider engine);
void ApplyTranscriptionNetworkPolicy(TranscriptionConfig &config);
void TranscribeWithBackend(
	not_null<HistoryItem*> item,
	EngineProvider engine,
	Fn<void(LocalTranscript)> done);
void CancelBackendTranscription(not_null<const HistoryItem*> item);
void CancelBackendTranscriptions(not_null<Main::Session*> session);

} // namespace AyuRecognition
