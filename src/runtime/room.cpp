// Fingerprint of SteamVR's room setup, to notice that it was redone since a reference pose was locked.
// SteamVR keeps one entry per tracking universe in <config>\chaperone_info.vrchap (JSON): its id, when room
// setup last ran, and where the standing origin is. A locked reference pose is a fixed place in that room, so a
// different universe or a moved origin means the pose may no longer be where the rig is.
#include "runtime.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <vector>

#include <windows.h>
#include <shlobj.h>

namespace ovrmc {

namespace {

std::string readSmallFile(const std::filesystem::path& file) {
	std::ifstream in(file, std::ios::binary);
	if (!in) return {};
	std::ostringstream ss;
	ss << in.rdbuf();
	std::string text = ss.str();
	if (text.size() > 8u * 1024u * 1024u) return {}; // not a room setup file
	return text;
}

// The value after "key" : at or after `from`, limited to `end`: a quoted string (unquoted) or a bare token.
std::string valueOf(const std::string& text, const char* key, size_t from, size_t end) {
	const std::string quoted = std::string("\"") + key + "\"";
	size_t at = text.find(quoted, from);
	if (at == std::string::npos || at >= end) return {};
	at = text.find(':', at + quoted.size());
	if (at == std::string::npos || at >= end) return {};
	++at;
	while (at < end && std::isspace(static_cast<unsigned char>(text[at]))) ++at;
	if (at >= end) return {};
	if (text[at] == '"') {
		const size_t close = text.find('"', at + 1);
		return close == std::string::npos || close > end ? std::string() : text.substr(at + 1, close - at - 1);
	}
	size_t stop = at;
	while (stop < end && !std::strchr(",}]\r\n", text[stop])) ++stop;
	std::string token = text.substr(at, stop - at);
	while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back()))) token.pop_back();
	return token;
}

// "Sun Dec 13 02:06:49 2026" as a number that sorts by time; 0 if it does not look like that.
long long sortableTime(const std::string& text) {
	char weekday[8] = {}, month[8] = {};
	int day = 0, hour = 0, minute = 0, second = 0, year = 0;
	if (sscanf_s(text.c_str(), "%7s %7s %d %d:%d:%d %d", weekday, 8u, month, 8u, &day, &hour, &minute, &second, &year) != 7) return 0;
	static const char* const kMonths = "JanFebMarAprMayJunJulAugSepOctNovDec";
	const char* found = std::strstr(kMonths, month);
	if (!found || std::strlen(month) != 3) return 0;
	const long long m = (found - kMonths) / 3 + 1;
	return ((((year * 100LL + m) * 100 + day) * 100 + hour) * 100 + minute) * 100 + second;
}

} // namespace

std::filesystem::path steamVrChaperoneFile() {
	try {
		PWSTR local = nullptr;
		if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)) || !local) return {};
		const std::filesystem::path paths = std::filesystem::path(local) / L"openvr" / L"openvrpaths.vrpath";
		CoTaskMemFree(local);
		const std::string text = readSmallFile(paths);
		// "config" : [ "C:\\Program Files (x86)\\Steam\\config" ]
		size_t at = text.find("\"config\"");
		if (at == std::string::npos) return {};
		at = text.find('"', text.find('[', at));
		if (at == std::string::npos) return {};
		std::string dir;
		for (size_t i = at + 1; i < text.size() && text[i] != '"'; ++i) {
			if (text[i] == '\\' && i + 1 < text.size()) ++i; // JSON escape: \\ and \/
			dir += text[i];
		}
		if (dir.empty()) return {};
		const int n = MultiByteToWideChar(CP_UTF8, 0, dir.data(), static_cast<int>(dir.size()), nullptr, 0);
		std::wstring wide(static_cast<size_t>(n > 0 ? n : 0), L'\0');
		if (n > 0) MultiByteToWideChar(CP_UTF8, 0, dir.data(), static_cast<int>(dir.size()), wide.data(), n);
		return std::filesystem::path(wide) / L"chaperone_info.vrchap";
	} catch (...) {
		return {};
	}
}

std::string roomSetupFingerprint(uint64_t universeId, const std::filesystem::path& chaperoneFile) {
	try {
		const std::filesystem::path file = chaperoneFile.empty() ? steamVrChaperoneFile() : chaperoneFile;
		if (file.empty()) return {};
		const std::string text = readSmallFile(file);
		if (text.empty()) return {};
		// One block per universe: from its "universeID" key back to the brace that opens it is not needed -
		// the keys of one universe all sit between two "collision_bounds" / "universeID" pairs, so cut at "{"
		// of each array element instead: every element holds exactly one "universeID".
		std::vector<std::pair<size_t, size_t>> blocks; // [begin, end) of each universe object
		const size_t list = text.find("\"universes\"");
		if (list == std::string::npos) return {};
		int depth = 0;
		size_t begin = 0;
		bool inString = false;
		for (size_t i = text.find('[', list); i != std::string::npos && i < text.size(); ++i) {
			const char c = text[i];
			if (inString) {
				if (c == '\\') ++i;
				else if (c == '"') inString = false;
				continue;
			}
			if (c == '"') inString = true;
			else if (c == '{') {
				if (depth++ == 0) begin = i;
			} else if (c == '}') {
				if (--depth == 0) blocks.emplace_back(begin, i + 1);
			} else if (c == ']' && depth == 0) {
				break;
			}
		}
		const std::string wanted = universeId != 0 ? std::to_string(universeId) : std::string();
		long long newest = -1;
		std::string best;
		for (const auto& [b, e] : blocks) {
			const std::string id = valueOf(text, "universeID", b, e);
			if (id.empty()) continue;
			const size_t standing = text.find("\"standing\"", b);
			if (standing == std::string::npos || standing >= e) continue;
			const size_t open = text.find('[', standing);
			const size_t close = open == std::string::npos ? open : text.find(']', open);
			if (close == std::string::npos || close >= e) continue;
			double v[3] = {0, 0, 0};
			{
				std::string numbers = text.substr(open + 1, close - open - 1);
				for (char& ch : numbers)
					if (ch == ',') ch = ' ';
				char* p = numbers.data();
				for (double& x : v) x = std::strtod(p, &p); // plain JSON numbers: no locale-dependent separator in play
			}
			const double yaw = std::strtod(valueOf(text, "yaw", close, e).c_str(), nullptr);
			if (!std::isfinite(v[0]) || !std::isfinite(v[1]) || !std::isfinite(v[2]) || !std::isfinite(yaw)) continue;
			// millimetres and tenths of a degree: a redone room setup moves these by far more, rounding noise by far less
			char buf[120];
			snprintf(buf, sizeof(buf), "%s:%lld,%lld,%lld,%lld", id.c_str(), std::llround(v[0] * 1000.0), std::llround(v[1] * 1000.0),
			         std::llround(v[2] * 1000.0), std::llround(yaw * 572.957795));
			if (!wanted.empty()) {
				if (id == wanted) return buf;
				continue;
			}
			const long long t = sortableTime(valueOf(text, "time", b, e));
			if (t > newest) {
				newest = t;
				best = buf;
			}
		}
		return best; // empty when the wanted universe has never had a room setup
	} catch (...) {
		return {};
	}
}

} // namespace ovrmc
