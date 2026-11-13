#include "fgpl/permissions.h"

#include <iostream>
#include <string>
#include <vector>

namespace {

int Failures = 0;

void Check(bool condition, const char *name) {
	if (condition) {
		std::cout << "ok: " << name << '\n';
	} else {
		std::cerr << "FAIL: " << name << '\n';
		++Failures;
	}
}

fgpl::Manifest ManifestWithScopes() {
	auto manifest = fgpl::Manifest();
	manifest.id = "test.scoped";
	auto local = fgpl::PermissionRequest();
	local.id = "net.local";
	local.ports = { { 8080, 65535 } };
	auto folder = fgpl::PermissionRequest();
	folder.id = "fs.folder";
	folder.mode = "write";
	manifest.permissions = { local, folder };
	return manifest;
}

} // namespace

int main() {
	const auto manifest = ManifestWithScopes();
	auto approved = fgpl::GrantDecision();
	approved.granted = { "net.local", "fs.folder" };
	approved.localPorts = { { 8080, 8080 } };
	approved.folder = "/chosen";

	const auto additions = fgpl::NewRequests(manifest, manifest, approved);
	Check(additions == std::vector<std::string>({
		"net.local:ports",
		"fs.folder:write",
	}), "missing parameter approvals request re-consent");
	const auto limited = fgpl::MakeGrants(manifest, approved);
	Check(limited.localPorts == approved.localPorts,
		"effective local ports are bounded by approved ports");
	Check(!limited.folderWritable,
		"manifest write mode does not widen an approved read-only folder");

	approved.localPorts = { { 8080, 65535 } };
	approved.folderWritable = true;
	const auto reauthorized = fgpl::MakeGrants(manifest, approved);
	Check(reauthorized.localPorts == manifest.permissions[0].ports,
		"explicit port approval enables the requested range");
	Check(reauthorized.folderWritable,
		"explicit folder approval enables write access");

	const auto intersection = fgpl::IntersectPorts(
		{ { 80, 90 }, { 8080, 8080 } },
		{ { 85, 8080 } });
	Check(intersection == std::vector<std::pair<int, int>>({
		{ 85, 90 },
		{ 8080, 8080 },
	}), "port intersections preserve disjoint approved ranges");
	Check(fgpl::PortsCovered(
		{ { 80, 90 }, { 91, 100 } },
		{ { 80, 100 } }), "adjacent approved ranges cover one request range");
	Check(!fgpl::PortsCovered(
		{ { 80, 90 } },
		{ { 80, 91 } }), "an uncovered port requires consent");
	Check(fgpl::IntersectPorts(
		{ { -1, 8080 }, { 8080, 8080 } },
		{ { 1, 8080 } }) == std::vector<std::pair<int, int>>({
		{ 8080, 8080 },
	}), "invalid approved ranges are rejected");

	std::cout << (Failures ? "FAILURES: " : "ALL OK: ") << Failures << '\n';
	return Failures ? 1 : 0;
}
