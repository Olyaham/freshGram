#pragma once

#include "fgpl/broker.h"
#include "fgpl/manifest.h"

#include <set>
#include <string>
#include <utility>
#include <vector>

namespace fgpl {

struct GrantDecision {
	std::set<std::string> granted;
	std::optional<std::set<int64_t>> chats;
	std::string folder;
	std::vector<std::pair<int, int>> localPorts;
	bool folderWritable = false;
	std::set<std::string> approvedScopes;
};

enum class Risk : uint8_t {
	ExfiltrationPossible,
	AnyServer,
	RawSockets,
	DeletedMessages,
	SendsInYourName,
	ChangesOutgoing,
	ChangesIncoming,
	Moderates,
	LocalNetwork,
	ChangesMessages,
	Background,
	Clipboard,
	Files,
	Folder,
	AiProvider,
	TranscribeProvider,
	FolderExfiltration,
	PluginMessages,
};

enum class Danger : uint8_t {
	Low,
	Medium,
	High,
};

[[nodiscard]] Danger PermissionDanger(
	const std::string &id,
	const std::string &scope = {});

struct RiskNote {
	Risk risk = Risk::ExfiltrationPossible;
	std::string text;
};

[[nodiscard]] std::vector<std::pair<int, int>> IntersectPorts(
	const std::vector<std::pair<int, int>> &approved,
	const std::vector<std::pair<int, int>> &requested);

[[nodiscard]] bool PortsCovered(
	const std::vector<std::pair<int, int>> &approved,
	const std::vector<std::pair<int, int>> &requested);

[[nodiscard]] Grants MakeGrants(
	const Manifest &manifest,
	const GrantDecision &decision);

[[nodiscard]] std::vector<RiskNote> RiskNotes(
	const std::set<std::string> &granted);

[[nodiscard]] std::vector<std::string> NewRequests(
	const Manifest &previous,
	const Manifest &next);

[[nodiscard]] std::vector<std::string> NewRequests(
	const Manifest &previous,
	const Manifest &next,
	const GrantDecision &approved);

} // namespace fgpl
