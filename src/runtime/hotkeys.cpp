// Keyboard shortcuts: key-name parsing and edge/repeat detection on top of GetAsyncKeyState.
#include "runtime.h"
#include "runtime_internal.h"

#include <atomic>
#include <cstring>

#include <windows.h>

namespace ovrmc {

namespace {

struct KeyName { const char* name; int vk; };
const KeyName kKeyNames[] = {
	{"SHIFT", VK_SHIFT},         {"CTRL", VK_CONTROL},        {"ALT", VK_MENU},
	{"LSHIFT", VK_LSHIFT},       {"RSHIFT", VK_RSHIFT},       {"LCTRL", VK_LCONTROL},
	{"RCTRL", VK_RCONTROL},      {"LALT", VK_LMENU},          {"RALT", VK_RMENU},
	{"CONTROL", VK_CONTROL},
	{"BACKQUOTE", VK_OEM_3},     {"TAB", VK_TAB},             {"CAPS", VK_CAPITAL},
	{"PLUS", VK_OEM_PLUS},       {"MINUS", VK_OEM_MINUS},     {"OPENBRACKET", VK_OEM_4},
	{"CLOSEBRACKET", VK_OEM_6},  {"SEMICOLON", VK_OEM_1},     {"QUOTE", VK_OEM_7},
	{"BACKSLASH", VK_OEM_5},     {"COMMA", VK_OEM_COMMA},     {"PERIOD", VK_OEM_PERIOD},
	{"SLASH", VK_OEM_2},         {"BACK", VK_BACK},           {"BACKSPACE", VK_BACK},
	{"CLR", VK_CLEAR},           {"RETURN", VK_RETURN},       {"ENTER", VK_RETURN},
	{"ESC", VK_ESCAPE},          {"ESCAPE", VK_ESCAPE},       {"SPACE", VK_SPACE},
	{"LEFT", VK_LEFT},           {"UP", VK_UP},               {"RIGHT", VK_RIGHT},
	{"DOWN", VK_DOWN},           {"INS", VK_INSERT},          {"INSERT", VK_INSERT},
	{"DEL", VK_DELETE},          {"DELETE", VK_DELETE},       {"HOME", VK_HOME},
	{"END", VK_END},             {"PGUP", VK_PRIOR},          {"PAGEUP", VK_PRIOR},
	{"PGDN", VK_NEXT},           {"PAGEDOWN", VK_NEXT},       {"NUMLOCK", VK_NUMLOCK},
	{"NUMDIVIDE", VK_DIVIDE},    {"NUMMULTIPLY", VK_MULTIPLY}, {"NUMSUBTRACT", VK_SUBTRACT},
	{"NUMADD", VK_ADD},          {"NUMDECIMAL", VK_DECIMAL},  {"NUMSEPARATOR", VK_SEPARATOR},
	{"PRTSC", VK_SNAPSHOT},      {"SCROLL", VK_SCROLL},       {"PAUSE", VK_PAUSE},
	{"SELECT", VK_SELECT},       {"PRINT", VK_PRINT},         {"HELP", VK_HELP},
	{"EXEC", VK_EXECUTE},
};

int keyFromName(std::string_view name) { // 0 if unknown
	if (name.size() == 1) {
		const char c = name[0];
		if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return c;
		return 0;
	}
	if (name.size() <= 3 && name[0] == 'F') { // F1..F24
		int n = 0;
		for (size_t i = 1; i < name.size(); ++i) {
			if (name[i] < '0' || name[i] > '9') { n = -1; break; }
			n = n * 10 + (name[i] - '0');
		}
		if (n >= 1 && n <= 24 && name[1] != '0') return VK_F1 + n - 1;
	}
	if (name.size() == 4 && name.substr(0, 3) == "NUM" && name[3] >= '0' && name[3] <= '9') return VK_NUMPAD0 + (name[3] - '0');
	for (const auto& k : kKeyNames)
		if (name == k.name) return k.vk;
	return 0;
}

bool defaultKeyState(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
std::atomic<detail::KeyStateFn> g_keyState{nullptr};

bool isRepeatable(Action a) {
	switch (a) {
	case Action::TranslationFilterInc:
	case Action::TranslationFilterDec:
	case Action::RotationFilterInc:
	case Action::RotationFilterDec:
	case Action::StabilizerInc:
	case Action::StabilizerDec:
	case Action::OffsetForward:
	case Action::OffsetBack:
	case Action::OffsetUp:
	case Action::OffsetDown:
	case Action::OffsetRight:
	case Action::OffsetLeft:
	case Action::RotateRight:
	case Action::RotateLeft:
		return true;
	default:
		return false;
	}
}

bool contains(const uint8_t* keys, int count, int vk) {
	for (int i = 0; i < count; ++i)
		if (keys[i] == vk) return true;
	return false;
}

} // namespace

namespace detail {

std::string normalizeShortcut(std::string_view text) {
	std::string r;
	r.reserve(text.size());
	for (const char c : text) {
		if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
		r += (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
	}
	if (r.empty()) r = "NONE";
	return r;
}

bool parseShortcut(std::string_view text, ParsedShortcut& out, std::string* error) {
	out = ParsedShortcut{};
	try {
		if (text.size() > 256) {
			if (error) *error = "shortcut too long";
			return false;
		}
		const std::string norm = normalizeShortcut(text);
		if (norm == "NONE") return true;
		ParsedShortcut parsed;
		size_t pos = 0;
		while (true) {
			size_t plus = norm.find('+', pos);
			if (plus == std::string::npos) plus = norm.size();
			const std::string_view token = std::string_view(norm).substr(pos, plus - pos);
			if (token.empty()) {
				if (error) *error = "empty key name in '" + norm + "'";
				return false;
			}
			if (token == "NONE") {
				if (error) *error = "NONE cannot be combined with other keys in '" + norm + "'";
				return false;
			}
			const int vk = keyFromName(token);
			if (vk <= 0 || vk > 255) {
				if (error) *error = "unknown key '" + std::string(token) + "' in '" + norm + "'";
				return false;
			}
			if (!contains(parsed.keys, parsed.count, vk)) {
				if (parsed.count >= kMaxShortcutKeys) {
					if (error) *error = "too many keys in '" + norm + "'";
					return false;
				}
				parsed.keys[parsed.count++] = static_cast<uint8_t>(vk);
			}
			if (plus == norm.size()) break;
			pos = plus + 1;
		}
		out = parsed;
		return true;
	} catch (...) {
		if (error) {
			try {
				*error = "out of memory";
			} catch (...) {
			}
		}
		return false;
	}
}

void setKeyStateSource(KeyStateFn fn) { g_keyState.store(fn); }

} // namespace detail

struct Hotkeys::Impl {
	struct Binding {
		Action action = Action::None;
		uint8_t keys[detail::kMaxShortcutKeys] = {};
		uint8_t keyCount = 0;
		uint8_t excluded[6] = {}; // modifier keys that must not be held
		uint8_t excludedCount = 0;
		bool repeat = false;
		bool down = false;
		double nextRepeat = 0;
	};
	std::vector<Binding> bindings;
	uint8_t fastKeys[detail::kMaxShortcutKeys] = {};
	int fastCount = 0;
	std::vector<uint8_t> watched; // every distinct virtual key we need, sampled once per poll
	bool state[256] = {};
	bool primed = false;
	// What the bindings were built from. The driver re-applies its settings on every value a client changes;
	// rebuilding then would forget which keys are down and swallow a press made in that moment.
	bool configured = false;
	std::map<Action, std::string> shortcuts;
	std::string fastModifier;
	std::vector<std::string> errors;

	void watch(int vk) {
		for (const uint8_t w : watched)
			if (w == vk) return;
		watched.push_back(static_cast<uint8_t>(vk));
	}
};

Hotkeys::Hotkeys() : impl_(std::make_unique<Impl>()) {}
Hotkeys::~Hotkeys() = default;

void Hotkeys::configure(const Settings& settings, std::vector<std::string>* errors) {
	try {
		Impl& d = *impl_;
		if (d.configured && d.shortcuts == settings.shortcuts && d.fastModifier == settings.fastModifier) {
			if (errors) errors->insert(errors->end(), d.errors.begin(), d.errors.end());
			return;
		}
		d.configured = false;
		d.shortcuts = settings.shortcuts;
		d.fastModifier = settings.fastModifier;
		d.errors.clear();
		std::vector<std::string> found;
		std::vector<std::string>* const out = errors;
		errors = &found;
		struct Publish { // on every way out: remember the messages and hand them to the caller
			Impl& d; std::vector<std::string>& found; std::vector<std::string>* out;
			~Publish() {
				try {
					d.errors = found;
					if (out) out->insert(out->end(), found.begin(), found.end());
				} catch (...) {
				}
			}
		} publish{d, found, out};
		d.bindings.clear();
		d.watched.clear();
		d.fastCount = 0;
		d.primed = false; // keys held right now (e.g. the reload_config shortcut itself) must not fire again
		std::memset(d.state, 0, sizeof(d.state));

		std::string err;
		detail::ParsedShortcut fast;
		if (!detail::parseShortcut(settings.fastModifier, fast, &err)) {
			if (errors) errors->push_back("fast_modifier: " + err);
			fast = {};
		}
		d.fastCount = fast.count;
		std::memcpy(d.fastKeys, fast.keys, sizeof(d.fastKeys));
		for (int i = 0; i < fast.count; ++i) d.watch(fast.keys[i]);

		d.bindings.reserve(static_cast<size_t>(Action::Count));
		for (const auto& [action, text] : settings.shortcuts) {
			const char* name = actionName(action);
			if (!name) continue; // None / Count / out of range
			detail::ParsedShortcut parsed;
			if (!detail::parseShortcut(text, parsed, &err)) {
				if (errors) errors->push_back(std::string(name) + ": " + err);
				continue;
			}
			if (parsed.count == 0) continue; // unbound
			Impl::Binding b;
			b.action = action;
			b.keyCount = static_cast<uint8_t>(parsed.count);
			std::memcpy(b.keys, parsed.keys, sizeof(b.keys));
			b.repeat = isRepeatable(action);
			// Modifiers that are neither part of the shortcut nor of the fast modifier block it.
			static const int kGroups[3][3] = {
				{VK_CONTROL, VK_LCONTROL, VK_RCONTROL}, {VK_SHIFT, VK_LSHIFT, VK_RSHIFT}, {VK_MENU, VK_LMENU, VK_RMENU}};
			for (const auto& g : kGroups) {
				const auto own = [&](int vk) { return contains(b.keys, b.keyCount, vk) || contains(fast.keys, fast.count, vk); };
				if (own(g[0])) continue;
				const bool left = own(g[1]), right = own(g[2]);
				if (left && right) continue;
				b.excluded[b.excludedCount++] = static_cast<uint8_t>(left ? g[2] : (right ? g[1] : g[0]));
			}
			for (int i = 0; i < b.keyCount; ++i) d.watch(b.keys[i]);
			for (int i = 0; i < b.excludedCount; ++i) d.watch(b.excluded[i]);
			d.bindings.push_back(b);
		}
	} catch (...) {
		impl_->bindings.clear();
		if (errors) {
			try {
				errors->push_back("out of memory while configuring shortcuts");
			} catch (...) {
			}
		}
	}
}

void Hotkeys::poll(double now, std::vector<ActionEvent>& out) {
	Impl& d = *impl_;
	if (d.bindings.empty()) return;
	detail::KeyStateFn source = g_keyState.load(std::memory_order_relaxed);
	if (!source) source = defaultKeyState;
	for (const uint8_t vk : d.watched) d.state[vk] = source(vk);

	bool fast = d.fastCount > 0;
	for (int i = 0; i < d.fastCount; ++i) fast = fast && d.state[d.fastKeys[i]];

	for (Impl::Binding& b : d.bindings) {
		bool down = true;
		for (int i = 0; i < b.keyCount && down; ++i) down = d.state[b.keys[i]];
		for (int i = 0; i < b.excludedCount && down; ++i) down = !d.state[b.excluded[i]];

		bool fire = false;
		if (!d.primed) {
			// first poll after configure(): only record the state
			b.nextRepeat = now + detail::kRepeatDelay;
		} else if (down && !b.down) {
			fire = true;
			b.nextRepeat = now + detail::kRepeatDelay;
		} else if (down && b.repeat) {
			if (now >= b.nextRepeat) {
				fire = true;
				b.nextRepeat = now + detail::kRepeatInterval;
			} else if (!(b.nextRepeat - now <= detail::kRepeatDelay)) {
				b.nextRepeat = now + detail::kRepeatDelay; // clock went backwards or is not a number
			}
		}
		b.down = down;
		if (fire) {
			try {
				out.push_back(ActionEvent{b.action, fast});
			} catch (...) {
			}
		}
	}
	d.primed = true;
}

} // namespace ovrmc
