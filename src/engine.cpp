// Wasteland Wardrobe - engine side: settings, looks, the biped hook, rebuilds, item list, outfits, co-save
// (GPL-3.0-or-later, see LICENSE)
//
// How it works: the game puts every worn armor on an actor's body (biped) through one function (TESObjectARMO "add to
// biped", OG 0x332AC0), called from four places. We replace those four calls:
//   * site A (0x1BE841) puts the skin (naked body) on a freshly cleared biped. After it, the look's shown items are
//     added, as if worn.
//   * sites B, C, D (0x5B93A1, 0x421B38, 0x4288D0) put worn items on. A real playable armor whose slots touch a hidden
//     slot or a slot of a shown item is skipped (not drawn).
// Real gear stays equipped, so stats don't change; only what is drawn does. Rebuilds run on several threads, so the
// hook only reads an immutable snapshot through one atomic pointer, and never allocates or locks.

#include "common.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>
#include <tuple>
#include <unordered_set>

namespace ww
{
	Settings              g_set;
	std::filesystem::path g_dllDir;
	std::atomic<DWORD>    g_mainThread{ 0 };
	namespace
	{
		thread_local int t_mainWork = 0;
	}
	MainWork::MainWork() { ++t_mainWork; }
	MainWork::~MainWork() { --t_mainWork; }
	bool OnMain() { return t_mainWork > 0 || GetCurrentThreadId() == g_mainThread; }

	// ------------------------------------------------------------------ logging
	void LogLine(const char * fmt, ...)
	{
		char buf[1024];
		va_list ap;
		va_start(ap, fmt);
		std::vsnprintf(buf, sizeof(buf), fmt, ap);
		va_end(ap);
		REX::INFO("{}", buf);
	}

	// ------------------------------------------------------------------ settings
	namespace
	{
		std::string IniString(const char * section, const char * key, const char * def)
		{
			wchar_t buf[2048];
			const std::filesystem::path ini = g_dllDir / L"WastelandWardrobe.ini";
			const std::wstring wsec(section, section + std::strlen(section));
			const std::wstring wkey(key, key + std::strlen(key));
			const std::wstring wdef(def, def + std::strlen(def));
			GetPrivateProfileStringW(wsec.c_str(), wkey.c_str(), wdef.c_str(), buf, 2048, ini.c_str());
			char out[4096];
			const int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, out, sizeof(out), nullptr, nullptr);
			std::string s = n > 0 ? std::string(out) : std::string();
			const auto semi = s.find(';');
			if (semi != std::string::npos)
				s.resize(semi);
			return Trim(s);
		}

		long IniInt(const char * section, const char * key, long def)
		{
			const std::string s = IniString(section, key, "");
			if (s.empty())
				return def;
			const bool hex = s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
			char * end = nullptr;
			const long v = std::strtol(s.c_str(), &end, hex ? 16 : 10);
			if (end && end != s.c_str())
				return v;
			_MESSAGE("ini: %s=%s could not be read - using %ld", key, s.c_str(), def);
			return def;
		}
	}

	void LoadSettings()
	{
		Settings s;
		s.hotkey = static_cast<int>(IniInt("General", "Hotkey", VK_OEM_PLUS));
		if (s.hotkey < 8 || s.hotkey > 254) {
			_MESSAGE("ini: Hotkey=0x%02X can't be used - using the = key", s.hotkey);
			s.hotkey = VK_OEM_PLUS;
		}
		s.npcHotkey = static_cast<int>(IniInt("General", "NPCHotkey", VK_OEM_MINUS));
		if (s.npcHotkey < 8 || s.npcHotkey > 254 || s.npcHotkey == s.hotkey)
			s.npcHotkey = 0;	// off
		s.logCalls = IniInt("General", "LogCalls", 0) != 0;
		s.camera = IniInt("Menu", "Camera", 1) != 0;
		s.hideHUD = IniInt("Menu", "HideHUD", 1) != 0;
		s.rebuildDelayMs = std::clamp(static_cast<int>(IniInt("Menu", "RebuildDelayMs", 120)), 0, 2000);
		s.hoverDelayMs = std::clamp(static_cast<int>(IniInt("Menu", "HoverPreviewMs", 200)), 0, 3000);
		s.fontSize = std::clamp(static_cast<int>(IniInt("Menu", "FontSize", 15)), 10, 24);
		s.cameraFOV = static_cast<float>(std::clamp(IniInt("Menu", "CameraFOV", 55), 20L, 110L));
		s.lightBrightness = static_cast<float>(std::clamp(IniInt("Light", "BrightnessPercent", 100), 10L, 400L)) / 100.0F;
		s.lightRadius = static_cast<float>(std::clamp(IniInt("Light", "Radius", 450), 100L, 2000L));
		s.freezeRedrawMs = std::clamp(static_cast<int>(IniInt("Menu", "FreezeRedrawMs", 150)), 0, 2000);
		s.reopenAfterLooks = IniInt("Menu", "ReopenAfterLooks", 1) != 0;
		s.looksCameraLeft = IniInt("Menu", "LooksCameraLeft", 1) != 0;
		s.showEmptySlots = IniInt("Menu", "ShowEmptySlots", 1) != 0;
		s.fixSlotConflict = IniInt("Fixes", "SlotConflict", 1) != 0;
		g_set = s;
	}

	// ------------------------------------------------------------------ text helpers
	std::string Trim(std::string s)
	{
		std::size_t a = 0, b = s.size();
		while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n'))
			++a;
		while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n'))
			--b;
		return s.substr(a, b - a);
	}

	std::string Lower(std::string_view s)
	{
		if (s.empty())
			return {};
		bool ascii = true;
		for (unsigned char c : s)
			if (c >= 0x80) {
				ascii = false;
				break;
			}
		if (ascii) {
			std::string out(s);
			for (auto & c : out)
				if (c >= 'A' && c <= 'Z')
					c = static_cast<char>(c - 'A' + 'a');
			return out;
		}
		const int wn = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
		if (wn <= 0)
			return std::string(s);
		std::wstring w(static_cast<std::size_t>(wn), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), wn);
		std::wstring l(w.size() + 8, L'\0');
		const int ln = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, w.c_str(), wn, l.data(), static_cast<int>(l.size()), nullptr, nullptr, 0);
		if (ln > 0)
			l.resize(static_cast<std::size_t>(ln));
		else
			l = w;
		const int on = WideCharToMultiByte(CP_UTF8, 0, l.c_str(), static_cast<int>(l.size()), nullptr, 0, nullptr, nullptr);
		std::string out(static_cast<std::size_t>(std::max(on, 0)), '\0');
		WideCharToMultiByte(CP_UTF8, 0, l.c_str(), static_cast<int>(l.size()), out.data(), on, nullptr, nullptr);
		return out;
	}

	std::string FormName(RE::TESForm * form)
	{
		if (!form)
			return {};
		return std::string(RE::TESFullName::GetFullName(*form));
	}

	std::string FileName(RE::TESForm * form)
	{
		const RE::TESFile * f = form ? form->GetFile(0) : nullptr;
		return f ? std::string(f->GetFilename()) : std::string();
	}

	std::string FormLabel(RE::TESForm * form)
	{
		if (!form)
			return "(none)";
		char buf[512];
		const std::string name = FormName(form);
		const std::string file = FileName(form);
		std::snprintf(buf, sizeof(buf), "\"%s\" %08X (%s)", name.c_str(), form->GetFormID(), file.empty() ? "?" : file.c_str());
		return buf;
	}

	std::string SlotList(std::uint32_t mask)
	{
		std::string s;
		for (int i = 0; i < 32; ++i)
			if (mask & (1u << i)) {
				if (!s.empty())
					s += ",";
				s += std::to_string(30 + i);
			}
		return s.empty() ? "-" : s;
	}

	RE::TESObjectARMO * AsArmor(RE::TESForm * form)
	{
		return form && form->GetFormType() == RE::ENUM_FORM_ID::kARMO ? static_cast<RE::TESObjectARMO *>(form) : nullptr;
	}

	// ------------------------------------------------------------------ form keys
	bool KeyOf(RE::TESForm * form, FormKey & out)
	{
		if (!form)
			return false;
		const RE::TESFile * f = form->GetFile(0);
		if (!f)
			return false;
		out.plugin = std::string(f->GetFilename());
		out.local = f->IsLight() ? (form->GetFormID() & 0xFFF) : (form->GetFormID() & 0xFFFFFF);
		return !out.plugin.empty();
	}

	RE::TESForm * FormOf(const FormKey & key)
	{
		auto * dh = RE::TESDataHandler::GetSingleton();
		if (!dh || key.plugin.empty())
			return nullptr;
		return dh->LookupForm(key.local, key.plugin);
	}

	RE::TESObjectARMO * ArmorOf(const FormKey & key) { return AsArmor(FormOf(key)); }

	// ------------------------------------------------------------------ looks
	std::uint32_t Look::ShowMask() const
	{
		std::uint32_t m = 0;
		for (auto * a : show)
			if (a)
				m |= a->bipedModelData.bipedObjectSlots;
		return m;
	}

	const std::vector<StyleMod *> * Look::StyleOf(RE::TESObjectARMO * a) const
	{
		auto it = styles.find(a);
		return it != styles.end() && !it->second.empty() ? &it->second : nullptr;
	}

	void Look::DropUnusedStyles()
	{
		std::erase_if(styles, [this](const auto & kv) { return kv.second.empty() || std::find(show.begin(), show.end(), kv.first) == show.end(); });
	}

	namespace
	{
		// What the hook reads. Plain data, never changed once published.
		constexpr std::size_t kMaxShow = 32;
		constexpr std::size_t kMaxActors = 48;
		struct Entry
		{
			std::uint32_t       id = 0;	// ref form ID (matched by ID, so an NPC that unloads and comes back keeps the look)
			bool                isPlayer = false;
			std::uint32_t       skip = 0;	// real playable armor touching these slots is not drawn
			std::uint32_t       count = 0;
			RE::TESObjectARMO * show[kMaxShow]{};
			RE::TBO_InstanceData * inst[kMaxShow]{};	// the item as the game would make it (template defaults), or none
		};
		struct Snapshot
		{
			std::uint32_t count = 0;
			Entry         e[kMaxActors];

			const Entry * Find(std::uint32_t id) const
			{
				for (std::uint32_t i = 0; i < count; ++i)
					if (e[i].id == id)
						return &e[i];
				return nullptr;
			}
		};

		std::atomic<const Snapshot *> g_snap{ nullptr };
		std::atomic<int>              g_readers{ 0 };
		std::mutex                    g_publishLock;
		std::mutex                    g_publishAll;	// 2.15: one Publish at a time, so an older snapshot can't land last (Fable review item 4)
		std::vector<const Snapshot *> g_retired;	// freed once no hook is running

		std::mutex                    g_lookLock;
		std::map<std::uint32_t, Look> g_looks;	// ref form ID -> look in use
		std::map<std::uint32_t, std::string> g_lookNames;	// ref form ID -> name when dressed (FF IDs can be reused)
		std::uint32_t                 g_previewID = 0;	// 0 = no preview
		Look                          g_preview;

		std::atomic<int> g_logBudget{ 4000 };
		thread_local bool t_quiet = false;	// 2.3: working out the item list's STYLES marks: no per-item log lines

		// Items made by the game get their object template's defaults (OBTS): a material swap (the blue bandana is
		// the red bandana's model with a blue swap), another addon, mods. A shown item is made the same way once,
		// on the main thread, and kept for the session (the instance data is shared by every actor showing it).
		struct Made
		{
			RE::TBO_InstanceData * data = nullptr;	// nullptr = no template data
			RE::ExtraDataList *    list = nullptr;	// what it was made with (holds the template's mod list)
		};
		std::mutex                                       g_instLock;
		std::unordered_map<RE::TESObjectARMO *, Made>    g_inst;
		std::map<std::pair<RE::TESObjectARMO *, std::vector<StyleMod *>>, RE::TBO_InstanceData *> g_styled;	// 2.0: item + styles
		// 2.0: the menu runs on the UI thread, not the main thread, so items it shows are made on the next rebuild
		// (a main-thread task) and the look is published again there before the 3D is rebuilt
		std::atomic<bool> g_publishOnMain{ false };

		RE::TBO_InstanceData * InstanceOf(RE::ExtraDataList * list)
		{
			auto * x = list ? list->GetByType<RE::ExtraInstanceData>() : nullptr;
			return x && x->data ? x->data.get() : nullptr;
		}

		RE::TBO_InstanceData * TemplateInstance(RE::TESObjectARMO * armo)
		{
			{
				std::lock_guard lk(g_instLock);
				if (auto it = g_inst.find(armo); it != g_inst.end())
					return it->second.data;
			}
			if (!OnMain()) {
				g_publishOnMain = true;
				static std::atomic<bool> told{ false };
				if (!told.exchange(true))
					_MESSAGE("instance: asked on thread %lu (main %lu) - made on the next redraw", GetCurrentThreadId(), g_mainThread.load());
				return nullptr;	// made the next time a look is published on the main thread
			}
			auto * list = new RE::ExtraDataList();	// kept: it holds the instance data
			RE::BGSMod::Template::Items::CreateInstanceDataForObjectAndExtra(*armo, *list, nullptr, true);
			RE::TBO_InstanceData * data = InstanceOf(list);
			if (data)
				data->IncRef();	// ours for the session
			if (!t_quiet)
				_MESSAGE("instance: %s %s", FormLabel(armo).c_str(), data ? "made from its template" : "has no template data");
			std::lock_guard lk(g_instLock);
			g_inst.emplace(armo, Made{ data, list });
			return data;
		}

		StyleMod * AsStyleMod(RE::TESForm * f) { return f && f->GetFormType() == RE::ENUM_FORM_ID::kOMOD ? static_cast<StyleMod *>(f) : nullptr; }

		// the mods the item's template put on it (with their attach index and rank)
		struct ModAt
		{
			StyleMod *   mod;
			std::uint8_t index, rank;
		};
		std::vector<ModAt> ModsIn(RE::ExtraDataList * list)
		{
			std::vector<ModAt> out;
			auto * x = list ? list->GetByType<RE::BGSObjectInstanceExtra>() : nullptr;
			if (!x || !x->values)
				return out;
			for (const auto & d : x->GetIndexData())
				if (StyleMod * m = AsStyleMod(RE::TESForm::GetFormByID(d.objectID)))
					out.push_back({ m, d.index, d.rank });
			return out;
		}

		std::vector<ModAt> TemplateMods(RE::TESObjectARMO * armo)
		{
			TemplateInstance(armo);
			RE::ExtraDataList * list = nullptr;
			{
				std::lock_guard lk(g_instLock);
				if (auto it = g_inst.find(armo); it != g_inst.end())
					list = it->second.list;
			}
			return ModsIn(list);
		}

		// 2.0: the item made with the template's mods, except that each picked style takes the place of what the
		// template put in that mod slot. Made once per item + styles, on the main thread, kept for the session.
		RE::TBO_InstanceData * StyledInstance(RE::TESObjectARMO * armo, const std::vector<StyleMod *> * styles)
		{
			if (!styles || styles->empty())
				return TemplateInstance(armo);
			const auto key = std::make_pair(armo, *styles);
			{
				std::lock_guard lk(g_instLock);
				if (auto it = g_styled.find(key); it != g_styled.end())
					return it->second;
			}
			if (!OnMain()) {
				g_publishOnMain = true;
				return TemplateInstance(armo);	// the plain item until a look is published on the main thread
			}
			TemplateInstance(armo);
			auto * list = new RE::ExtraDataList();	// kept: it holds the instance data
			RE::BGSMod::Template::Items::CreateInstanceDataForObjectAndExtra(*armo, *list, nullptr, true);
			auto * extra = list->GetByType<RE::BGSObjectInstanceExtra>();
			if (!extra) {
				extra = new RE::BGSObjectInstanceExtra();
				list->AddExtra(extra);
			}
			std::string what;
			for (StyleMod * m : *styles) {
				std::uint8_t index = 0, rank = 1;
				for (const ModAt & d : ModsIn(list))
					if (StylePoint(d.mod) == StylePoint(m)) {	// the template's mod in this slot gives way
						index = d.index;
						rank = d.rank ? d.rank : 1;
						extra->RemoveMod(d.mod, d.index);
					}
				extra->AddMod(*m, index, rank, false);
				what += (what.empty() ? "" : ", ") + StyleName(m) + (extra->HasMod(*m) ? "" : " (NOT TAKEN)");
			}
			(void)list->RemoveExtra<RE::ExtraInstanceData>();	// made again from the new mod list
			RE::BGSMod::Template::Items::CreateInstanceDataForObjectAndExtra(*armo, *list, nullptr, false);
			RE::TBO_InstanceData * data = InstanceOf(list);
			const char * how = "made";
			if (!data) {	// fallback: the mods applied straight onto new instance data
				RE::BSTSmartPointer<RE::TBO_InstanceData> made;
				armo->ApplyMods(made, extra);
				data = made.get();
				if (data)
					data->IncRef();	// keeps it after `made` lets go
				how = data ? "made (mods applied)" : "FAILED - drawn with its defaults";
			} else
				data->IncRef();	// ours for the session
			if (data) {
				const auto * ai = static_cast<RE::TESObjectARMO::InstanceData *>(data);
				std::string swaps;
				for (std::uint32_t k = 0; ai->materialSwaps && k < ai->materialSwaps->size() && k < 4; ++k) {
					char b[16];
					const RE::TESForm * f = (*ai->materialSwaps)[k];
					std::snprintf(b, sizeof(b), " %08X", f ? f->GetFormID() : 0u);
					swaps += b;
				}
				_MESSAGE("style: %s + %s: %s (%u material swap(s)%s, model %u, colour %.3f)", FormLabel(armo).c_str(), what.c_str(), how,
					ai->materialSwaps ? ai->materialSwaps->size() : 0u, swaps.c_str(), ai->index, static_cast<double>(ai->colorRemappingIndex));
			} else
				_MESSAGE("style: %s + %s: %s", FormLabel(armo).c_str(), what.c_str(), how);
			if (!data)
				data = TemplateInstance(armo);
			std::lock_guard lk(g_instLock);
			g_styled.emplace(key, data);
			return data;
		}

		void Publish()
		{
			std::lock_guard all(g_publishAll);
			std::vector<std::pair<std::uint32_t, Look>> now;
			{
				std::lock_guard lk(g_lookLock);
				for (auto & [id, l] : g_looks)
					now.emplace_back(id, id == g_previewID ? g_preview : l);
				if (g_previewID && !g_looks.contains(g_previewID))
					now.emplace_back(g_previewID, g_preview);
			}
			auto * snap = new Snapshot();
			for (auto & [id, look] : now) {
				if (!look.enabled || look.Empty() || snap->count >= kMaxActors)
					continue;
				Entry & e = snap->e[snap->count++];
				e.id = id;
				e.isPlayer = id == kPlayerID;
				e.skip = look.hide | look.ShowMask();
				for (auto * s : look.show)
					if (s && e.count < kMaxShow) {
						e.inst[e.count] = StyledInstance(s, look.StyleOf(s));
						e.show[e.count++] = s;
					}
			}
			std::lock_guard lk(g_publishLock);
			const Snapshot * old = g_snap.exchange(snap);
			if (old)
				g_retired.push_back(old);
			if (g_readers.load() == 0) {
				for (auto * s : g_retired)
					delete s;
				g_retired.clear();
			}
		}

		// slots that need redrawing between two looks
		// 2.2: only what really differs. Before, every shown slot counted, so a redraw ran (and the body blinked for a
		// frame) even when nothing changed, e.g. closing the item list, and every change rebuilt the head with a hat on.
		std::uint32_t Changed(const Look & before, const Look & after)
		{
			const bool drawnBefore = before.enabled && !before.Empty();
			const bool drawnAfter = after.enabled && !after.Empty();
			if (!drawnBefore && !drawnAfter)
				return 0;	// neither changes what is drawn (look off, or nothing in it)
			if (drawnBefore != drawnAfter)
				return before.hide | after.hide | before.ShowMask() | after.ShowMask();
			std::uint32_t c = before.hide ^ after.hide;
			auto sameStyle = [](const Look & a, const Look & b, RE::TESObjectARMO * item) {
				const auto * sa = a.StyleOf(item);
				const auto * sb = b.StyleOf(item);
				return sa == sb || (sa && sb && *sa == *sb);
			};
			// a shown item in only one look, or with another style: its slots (the real items under it come back or go)
			auto diff = [&](const Look & a, const Look & b) {
				for (auto * item : a.show) {
					if (!item)
						continue;
					const bool inB = std::find(b.show.begin(), b.show.end(), item) != b.show.end();
					if (!inB || !sameStyle(a, b, item))
						c |= item->bipedModelData.bipedObjectSlots;
				}
			};
			diff(before, after);
			diff(after, before);
			return c;
		}
	}

	// ------------------------------------------------------------------ styles (2.0)
	namespace
	{
		bool                                                              g_styleIndexBuilt = false;
		std::unordered_map<std::uint16_t, std::vector<StyleMod *>>        g_styleMods;	// mod slot -> look-changing armor mods with a recipe
		std::unordered_map<RE::TESObjectARMO *, std::vector<StyleGroup>> g_styles;	// per item, worked out once (main thread)
		std::mutex                                                        g_stylesLock;	// g_styles, g_stylesAsked
		std::unordered_set<RE::TESObjectARMO *>                           g_stylesAsked;	// queued for the main thread
		std::atomic<std::uint32_t>                                        g_stylesMade{ 0 };	// bumped when an item's styles are worked out
		std::unordered_map<RE::TESObjectARMO *, std::vector<std::string>> g_styleLog;	// 2.3: details of quietly made items, logged when asked for

		// a mod changes the look when it sets a material swap, the model index or the colour of armor
		bool ChangesLook(const StyleMod * m)
		{
			RE::BGSMod::Attachment::Mod::Data d{};
			m->GetData(d);
			for (std::uint32_t i = 0; d.propertyMods && i < d.propertyModCount; ++i) {
				const std::uint32_t t = d.propertyMods[i].target;
				if (t == std::to_underlying(RE::BGSMod::Property::ARMOR::kMaterialSwaps) || t == std::to_underlying(RE::BGSMod::Property::ARMOR::kIndex) ||
					t == std::to_underlying(RE::BGSMod::Property::ARMOR::kColorRemappingIndex))
					return true;
			}
			return false;
		}

		void FindTargetKeywords(StyleMod * any);

		void BuildStyleIndex()
		{
			g_styleIndexBuilt = true;
			auto * dh = RE::TESDataHandler::GetSingleton();
			if (!dh)
				return;
			// the workbench offers a mod when a recipe makes it
			std::unordered_set<StyleMod *> recipe;
			for (RE::BGSConstructibleObject * c : dh->GetFormArray<RE::BGSConstructibleObject>()) {
				RE::TESForm * made = c ? c->createdItem : nullptr;
				if (!made)
					continue;
				if (StyleMod * m = AsStyleMod(made))
					recipe.insert(m);
				else if (made->GetFormType() == RE::ENUM_FORM_ID::kFLST)
					for (RE::TESForm * f : static_cast<RE::BGSListForm *>(made)->arrayOfForms)
						if (StyleMod * lm = AsStyleMod(f))
							recipe.insert(lm);
			}
			std::size_t n = 0;
			for (StyleMod * m : dh->GetFormArray<StyleMod>()) {
				if (!m || !recipe.contains(m) || m->targetFormType != RE::ENUM_FORM_ID::kARMO || !ChangesLook(m))
					continue;
				g_styleMods[m->attachPoint.keywordIndex].push_back(m);
				++n;
			}
			_MESSAGE("styles: %zu look-changing armor mods with a recipe, in %zu mod slots", n, g_styleMods.size());
			if (!g_styleMods.empty())
				FindTargetKeywords(g_styleMods.begin()->second.front());
		}

		bool ArmorHasKeyword(RE::TESObjectARMO * a, const RE::BGSKeyword * kw)
		{
			if (!kw)
				return false;
			const RE::BGSKeywordForm & kf = *a;
			for (std::uint32_t i = 0; kf.keywords && i < kf.numKeywords; ++i)
				if (kf.keywords[i] == kw)
					return true;
			return false;
		}

		// 2.0: a mod's TARGET keywords (MNAM, like ma_Armor_Combat_Torso: which items the workbench offers it for) are
		// not kept in the mod itself but in a table on the side, read by a small game function. That function is found
		// at run time in the mod's own load function (vtable slot 9), where the MNAM chunk is handled:
		//   sub e?x, 6 / je ... / cmp e?x, 1 / jne ... / mov rcx, <mod> / call <lookup>
		struct TargetKeywords
		{
			std::uint16_t * index;	// typed keyword indices
			std::uint32_t   count;
		};
		using TargetKeywords_t = TargetKeywords *(StyleMod *);
		TargetKeywords_t * g_targetKeywords = nullptr;
		bool               g_targetKeywordsTried = false;

		std::uintptr_t FollowJumps(std::uintptr_t a)
		{
			for (int k = 0; k < 4; ++k) {
				const auto * p = reinterpret_cast<const std::uint8_t *>(a);
				if (p[0] != 0xE9)
					break;
				std::int32_t rel;
				std::memcpy(&rel, p + 1, 4);
				a = a + 5 + rel;
			}
			return a;
		}

		void FindTargetKeywords(StyleMod * any)
		{
			g_targetKeywordsTried = true;
			if (!any)
				return;
			const auto * vt = *reinterpret_cast<const std::uintptr_t * const *>(any);
			const std::uintptr_t load = FollowJumps(vt[9]);
			const auto * p = reinterpret_cast<const std::uint8_t *>(load);
			for (std::size_t i = 8; i < 0x1800; ++i) {
				std::size_t j = i;
				if (p[j] == 0x41)
					++j;
				if (p[j] == 0x83 && (p[j + 1] & 0xF8) == 0xF8 && p[j + 2] == 0x01)	// cmp r32, 1 (NG / AE)
					j += 3;
				else if (p[j] == 0xFF && (p[j + 1] & 0xF8) == 0xC8)	// dec r32 (OG)
					j += 2;
				else
					continue;
				if (p[j] != 0x0F || p[j + 1] != 0x85)	// jne rel32
					continue;
				j += 6;
				if ((p[j] & 0xF0) != 0x40 || p[j + 1] != 0x8B || (p[j + 2] & 0xF8) != 0xC8)	// mov rcx, reg
					continue;
				j += 3;
				if (p[j] != 0xE8)	// call lookup
					continue;
				bool sub6 = false;	// the MNAM case comes right after the LNAM one (sub r32, 6)
				for (std::size_t b = (i > 24 ? i - 24 : 0); b < i && !sub6; ++b)
					sub6 = p[b] == 0x83 && (p[b + 1] & 0xF8) == 0xE8 && p[b + 2] == 0x06;
				if (!sub6)
					continue;
				std::int32_t rel;
				std::memcpy(&rel, p + j + 1, 4);
				std::uintptr_t fn = FollowJumps(reinterpret_cast<std::uintptr_t>(p + j + 5) + rel);
				// OG calls "find or add" there: push rdi / sub rsp, 40h / mov rdi, rcx / call find. Use the find
				// (NG / AE call the find directly), so mods without target keywords aren't added to the game's table.
				static constexpr std::uint8_t kFindOrAdd[] = { 0x40, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8B, 0xF9, 0xE8 };
				if (std::memcmp(reinterpret_cast<const void *>(fn), kFindOrAdd, sizeof(kFindOrAdd)) == 0) {
					std::memcpy(&rel, reinterpret_cast<const void *>(fn + sizeof(kFindOrAdd)), 4);
					fn = FollowJumps(fn + sizeof(kFindOrAdd) + 4 + rel);
				}
				g_targetKeywords = reinterpret_cast<TargetKeywords_t *>(fn);
				const std::uintptr_t base = REX::FModule::GetExecutingModule().GetBaseAddress();
				_MESSAGE("styles: target keyword lookup found (%llX)", static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(g_targetKeywords) - base));
				return;
			}
			_MESSAGE("WARNING: styles: the target keyword lookup wasn't found - every armor mod in a slot is offered");
		}

		// which keyword types the target list uses (worked out from the data: the one that resolves)
		RE::BGSKeyword * TargetKeyword(std::uint16_t idx)
		{
			if (auto * k = RE::BGSKeyword::GetTypedKeywordByIndex(RE::KeywordType::kModAssociation, idx))
				return k;
			return RE::BGSKeyword::GetTypedKeywordByIndex(RE::KeywordType::kInstantiationFilter, idx);
		}

		// the workbench offers a mod for an item when the mod has no target keywords or the item has one of them
		bool FitsArmor(StyleMod * m, RE::TESObjectARMO * a)
		{
			if (!g_targetKeywords)
				return true;
			const TargetKeywords * t = g_targetKeywords(m);
			if (!t || !t->index || t->count == 0)
				return true;
			for (std::uint32_t i = 0; i < t->count; ++i)
				if (t->index[i] != 0xFFFF && ArmorHasKeyword(a, TargetKeyword(t->index[i])))
					return true;
			return false;
		}

		std::string TargetText(StyleMod * m)
		{
			std::string s;
			const TargetKeywords * t = g_targetKeywords ? g_targetKeywords(m) : nullptr;
			for (std::uint32_t i = 0; t && t->index && i < t->count && i < 4; ++i) {
				const RE::BGSKeyword * k = t->index[i] != 0xFFFF ? TargetKeyword(t->index[i]) : nullptr;
				s += (s.empty() ? "" : " ") + std::string(k && k->formEditorID.c_str() ? k->formEditorID.c_str() : "?");
			}
			return s.empty() ? std::string("(any)") : s;
		}

		// what a mod does to the look: the model it picks, a material swap, a colour
		struct Effect
		{
			std::int64_t  index = -1;
			std::uint64_t swap = 0;	// MSWP (form pointer or form ID as stored)
			std::uint64_t color = 0;
			bool          any = false;
			bool operator==(const Effect &) const = default;
			bool operator<(const Effect & o) const { return std::tie(index, swap, color) < std::tie(o.index, o.swap, o.color); }
		};
		Effect EffectOf(const StyleMod * m)
		{
			Effect e;
			RE::BGSMod::Attachment::Mod::Data d{};
			m->GetData(d);
			for (std::uint32_t i = 0; d.propertyMods && i < d.propertyModCount; ++i) {
				const auto & pm = d.propertyMods[i];
				std::uint64_t raw;
				std::memcpy(&raw, &pm.data, sizeof(raw));
				if (pm.target == std::to_underlying(RE::BGSMod::Property::ARMOR::kIndex)) {
					e.index = pm.data.mm.min.i;
					e.any = true;
				} else if (pm.target == std::to_underlying(RE::BGSMod::Property::ARMOR::kMaterialSwaps)) {
					e.swap = raw;
					e.any = true;
				} else if (pm.target == std::to_underlying(RE::BGSMod::Property::ARMOR::kColorRemappingIndex)) {
					e.color = raw;
					e.any = true;
				}
			}
			return e;
		}

		std::uint32_t SwapID(std::uint64_t raw)
		{
			if (!raw)
				return 0;
			if (raw < 0x100000000ull)
				return static_cast<std::uint32_t>(raw);	// still a form ID
			return reinterpret_cast<RE::TESForm *>(raw)->GetFormID();
		}

		// "ap_Armor_Paint" -> "PAINT"
		std::string PointLabel(std::uint16_t point)
		{
			const RE::BGSKeyword * kw = RE::BGSKeyword::GetTypedKeywordByIndex(RE::KeywordType::kAttachPoint, point);
			std::string id = kw && kw->formEditorID.c_str() ? std::string(kw->formEditorID.c_str()) : std::string();
			for (const char * cut : { "ap_", "armor_", "Armor_", "arm_" })
				if (id.size() > std::strlen(cut) && Lower(id.substr(0, std::strlen(cut))) == Lower(cut))
					id.erase(0, std::strlen(cut));
			for (auto & c : id) {
				if (c == '_')
					c = ' ';
				else if (c >= 'a' && c <= 'z')
					c = static_cast<char>(c - 'a' + 'A');
			}
			id = Trim(id);
			return id.empty() ? std::string("STYLE") : id;
		}
	}

	std::uint16_t StylePoint(const StyleMod * m) { return m ? m->attachPoint.keywordIndex : 0xFFFF; }

	std::string StyleName(StyleMod * m)
	{
		std::string n = m ? Trim(FormName(m)) : std::string();
		if (n.empty() && m) {
			char b[32];
			std::snprintf(b, sizeof(b), "Style %08X", m->GetFormID());
			n = b;
		}
		return n;
	}

	const std::vector<StyleGroup> & StylesOf(RE::TESObjectARMO * armo, bool quiet)
	{
		static const std::vector<StyleGroup> none;
		if (!armo)
			return none;
		{
			std::lock_guard lk(g_stylesLock);
			if (auto it = g_styles.find(armo); it != g_styles.end()) {
				if (!quiet)
					if (auto lg = g_styleLog.find(armo); lg != g_styleLog.end()) {	// made quietly for the list: log it now
						for (const auto & line : lg->second)
							_MESSAGE("%s", line.c_str());
						g_styleLog.erase(lg);
					}
				return it->second;	// never changed once made (node map: the reference stays good)
			}
			if (!OnMain()) {
				// the menu (UI thread) asks: work it out on the main thread, the menu redraws when StylesMade() changes
				static std::atomic<bool> told{ false };
				if (!told.exchange(true))
					_MESSAGE("styles: asked on thread %lu (main %lu) - worked out there", GetCurrentThreadId(), g_mainThread.load());
				if (g_stylesAsked.insert(armo).second)
					if (const auto * task = F4SE::GetTaskInterface())
						task->AddTask([armo, quiet]() {
							MainWork mw;
							StylesOf(armo, quiet);
						});
				return none;
			}
		}
		if (!g_styleIndexBuilt)
			BuildStyleIndex();
		// 2.3: lines go to the log now, or (quiet) are kept until the item is asked for without quiet
		std::vector<std::string> logLines;
		auto logLine = [&logLines, quiet](const char * fmt, auto... args) {
			char b[1024];
			std::snprintf(b, sizeof(b), fmt, args...);
			if (quiet)
				logLines.emplace_back(b);
			else
				_MESSAGE("%s", b);
		};
		t_quiet = quiet;
		const std::vector<ModAt> defs = TemplateMods(armo);
		t_quiet = false;
		// the item's own mod slots, and slots its default mods add
		std::vector<std::uint16_t> points;
		auto add = [&points](const RE::BGSAttachParentArray & p) {
			for (std::uint32_t i = 0; p.array && i < p.size; ++i)
				if (std::find(points.begin(), points.end(), p.array[i].keywordIndex) == points.end())
					points.push_back(p.array[i].keywordIndex);
		};
		add(armo->attachParents);
		for (const ModAt & d : defs)
			add(d.mod->attachParents);
		// models the item has (an index with no model would draw nothing)
		std::vector<std::int64_t> models;
		for (const auto & ad : armo->modelArray)
			models.push_back(ad.index);
		// 2.0 (second try): two groups, TYPE = mods that pick another model (light / sturdy / heavy, tiers that
		// change the mesh) and PAINT = mods that only swap materials or colours. Only what the workbench offers for this
		// item, one entry per look (same model + swap + colour = same look, first name kept), nothing that looks like
		// the default.
		StyleGroup type, paint;
		type.label = "TYPE";
		paint.label = "PAINT";
		std::map<Effect, StyleMod *> seenType, seenPaint;
		std::vector<Effect>          defEffects;
		for (const ModAt & d : defs) {
			const Effect e = EffectOf(d.mod);
			if (!e.any)
				continue;
			StyleGroup & g = e.index >= 0 ? type : paint;
			g.defs.push_back(d.mod);
			if (std::find(g.points.begin(), g.points.end(), StylePoint(d.mod)) == g.points.end())
				g.points.push_back(StylePoint(d.mod));
			defEffects.push_back(e);
		}
		std::size_t other = 0, noModel = 0, same = 0, dup = 0;
		for (std::uint16_t pt : points) {
			auto it = g_styleMods.find(pt);
			if (it == g_styleMods.end())
				continue;
			for (StyleMod * m : it->second) {
				if (!FitsArmor(m, armo)) {
					++other;
					continue;
				}
				const Effect e = EffectOf(m);
				const bool isType = e.index >= 0;
				if (isType && std::find(models.begin(), models.end(), e.index) == models.end()) {
					++noModel;
					continue;
				}
				if (std::find(defEffects.begin(), defEffects.end(), e) != defEffects.end()) {
					++same;
					continue;
				}
				auto & seen = isType ? seenType : seenPaint;
				if (auto f = seen.find(e); f != seen.end()) {
					++dup;
					if (Lower(StyleName(m)) < Lower(StyleName(f->second)))
						f->second = m;	// keep one name for the look, the same one every time
					continue;
				}
				seen.emplace(e, m);
				StyleGroup & g = isType ? type : paint;
				if (std::find(g.points.begin(), g.points.end(), pt) == g.points.end())
					g.points.push_back(pt);
			}
		}
		for (auto * g : { &type, &paint }) {
			for (auto & [e, m] : (g == &type ? seenType : seenPaint))
				g->options.push_back(m);
			std::sort(g->options.begin(), g->options.end(), [](StyleMod * x, StyleMod * y) { return Lower(StyleName(x)) < Lower(StyleName(y)); });
		}
		std::vector<StyleGroup> out;
		for (auto * g : { &type, &paint })
			if (!g->options.empty()) {
				std::string defs1;
				for (StyleMod * d : g->defs)
					defs1 += (defs1.empty() ? "" : ", ") + StyleName(d);
				logLine("styles: %s: %s - %zu to choose from, default %s", FormLabel(armo).c_str(), g->label.c_str(), g->options.size(),
					defs1.empty() ? "none" : defs1.c_str());
				out.push_back(std::move(*g));
			}
		if (!out.empty() || !quiet)	// quiet: items with nothing to choose say nothing
			logLine("styles: %s: left out %zu for other items, %zu without a model here, %zu same as the default, %zu duplicates", FormLabel(armo).c_str(),
				other, noModel, same, dup);
		// every option, with what it changes (to check a list against the workbench data)
		auto effectText = [](const StyleMod * m) {
			const Effect e = EffectOf(m);
			std::string t;
			char        b[64];
			if (e.index >= 0) {
				std::snprintf(b, sizeof(b), "model %lld", static_cast<long long>(e.index));
				t += b;
			}
			if (e.swap) {
				std::snprintf(b, sizeof(b), "%sswap %08X", t.empty() ? "" : ", ", SwapID(e.swap));
				t += b;
			}
			if (e.color) {
				std::snprintf(b, sizeof(b), "%scolour %llX", t.empty() ? "" : ", ", static_cast<unsigned long long>(e.color));
				t += b;
			}
			return t.empty() ? std::string("nothing") : t;
		};
		for (const auto & g : out) {
			for (StyleMod * d : g.defs)
				logLine("styles:   %s default %s: %s", g.label.c_str(), FormLabel(d).c_str(), effectText(d).c_str());
			for (StyleMod * m : g.options)
				logLine("styles:   %s %s: %s; targets %s", g.label.c_str(), FormLabel(m).c_str(), effectText(m).c_str(), TargetText(m).c_str());
		}
		std::lock_guard lk(g_stylesLock);
		const auto & made = g_styles.emplace(armo, std::move(out)).first->second;
		if (quiet && !logLines.empty() && !made.empty())
			g_styleLog[armo] = std::move(logLines);
		++g_stylesMade;
		return made;
	}

	std::uint32_t StylesMade() { return g_stylesMade.load(); }

	bool HasStyles(RE::TESObjectARMO * armo, bool quiet) { return !StylesOf(armo, quiet).empty(); }

	std::string StyleText(const Look & look, RE::TESObjectARMO * armo)
	{
		std::string s;
		if (const auto * st = look.StyleOf(armo))
			for (StyleMod * m : *st)
				s += (s.empty() ? "" : ", ") + StyleName(m);
		return s;
	}

	Look WithGroupStyle(Look l, RE::TESObjectARMO * armo, const StyleGroup & g, StyleMod * mod)
	{
		for (std::uint16_t pt : g.points)
			l = WithStyle(std::move(l), armo, pt, nullptr);
		if (mod)
			l = WithStyle(std::move(l), armo, StylePoint(mod), mod);
		return l;
	}

	Look WithStyle(Look l, RE::TESObjectARMO * armo, std::uint16_t point, StyleMod * mod)
	{
		auto & v = l.styles[armo];
		std::erase_if(v, [point](StyleMod * m) { return StylePoint(m) == point; });
		if (mod)
			v.push_back(mod);
		std::sort(v.begin(), v.end(), [](StyleMod * x, StyleMod * y) { return StylePoint(x) < StylePoint(y); });
		if (v.empty())
			l.styles.erase(armo);
		return l;
	}

	RE::Actor * ActorByID(std::uint32_t id)
	{
		if (id == kPlayerID)
			return RE::PlayerCharacter::GetSingleton();
		RE::TESForm * f = RE::TESForm::GetFormByID(id);
		if (!f || f->GetFormType() != RE::ENUM_FORM_ID::kACHR)
			return nullptr;
		return static_cast<RE::Actor *>(f);
	}

	std::string ActorName(RE::Actor * a)
	{
		if (!a)
			return {};
		if (a == RE::PlayerCharacter::GetSingleton())
			return "You";
		const char * n = a->GetDisplayFullName();
		std::string s = n ? n : "";
		if (Trim(s).empty())
			s = FormName(a->GetNPC());
		if (Trim(s).empty()) {
			char b[32];
			std::snprintf(b, sizeof(b), "NPC %08X", a->GetFormID());
			s = b;
		}
		return s;
	}

	Look GetLook(std::uint32_t id)
	{
		std::lock_guard lk(g_lookLock);
		auto it = g_looks.find(id);
		return it != g_looks.end() ? it->second : Look();
	}

	void SetLook(std::uint32_t id, const Look & look, const char * why)
	{
		std::uint32_t changed;
		Look          beforeCopy;
		const std::string name = id == kPlayerID ? std::string() : ActorName(ActorByID(id));
		{
			std::lock_guard lk(g_lookLock);
			auto it = g_looks.find(id);
			const Look none;
			const Look & before = g_previewID == id ? g_preview : (it != g_looks.end() ? it->second : none);
			beforeCopy = before;
			changed = Changed(before, look);
			if (look.Empty()) {
				g_looks.erase(id);	// RESET ALL on an NPC removes their entry
				g_lookNames.erase(id);
			} else {
				g_looks[id] = look;
				if (!name.empty())
					g_lookNames[id] = name;
			}
			if (g_previewID == id)
				g_previewID = 0;
		}
		std::size_t styled = 0;
		for (auto * a : look.show)
			if (look.StyleOf(a))
				++styled;
		_MESSAGE("look %08X (%s): %s, hidden %s, shown %zu item(s)%s", id, why, look.enabled ? "on" : "OFF", SlotList(look.hide).c_str(), look.show.size(),
			styled ? (", " + std::to_string(styled) + " with a style").c_str() : "");
		Publish();
		RequestRebuild(id, changed, &beforeCopy);
	}

	void PreviewLook(std::uint32_t id, const Look * look)
	{
		std::uint32_t changed = 0, other = 0;
		Look          beforeCopy;
		{
			std::lock_guard lk(g_lookLock);
			const Look none;
			auto kept = [&](std::uint32_t i) -> const Look & {
				auto it = g_looks.find(i);
				return it != g_looks.end() ? it->second : none;
			};
			const Look & before = g_previewID == id ? g_preview : kept(id);
			if (g_previewID && g_previewID != id) {	// a preview on someone else ends
				other = g_previewID;
				changed = Changed(g_preview, kept(other));
				RequestRebuild(other, changed, &g_preview);
			}
			const Look & after = look ? *look : kept(id);
			beforeCopy = before;
			changed = Changed(before, after);
			if (look) {
				g_preview = *look;
				g_previewID = id;
			} else
				g_previewID = 0;
		}
		Publish();
		RequestRebuild(id, changed, &beforeCopy);
	}

	// ------------------------------------------------------------------ holstered weapons (2.3)
	// Classic Holstered Weapons (and mods like it) copies the weapon's model when it is put away and hangs the copy on
	// a node of the body: "VHWWeapon", under its holster nodes WeaponRifleBone / WeaponPistolUp / WeaponMelee1H /
	// WeaponMelee2H (or straight on Pelvis / RLeg_Thigh when the skeleton has no holster nodes). Drawing the weapon
	// takes the copy off again. Hiding = the game's own "culled" flag on those nodes (children are hidden with
	// them, so a copy hung on a hidden holster node never shows). The weapon in the hands (node "Weapon") is never
	// touched. A redraw or a new copy makes them show again, so this is checked a few times a second.
	namespace
	{
		std::mutex                 g_holsterLock;
		std::set<std::uint32_t>    g_holsterHide;	// ref IDs (player 0x14)
		std::set<std::uint32_t>    g_holsterShowAgain;	// turned off: shown again once
		std::atomic<bool>          g_holsterAny{ false };
		std::vector<RE::BSFixedString> g_holsterNames;	// main thread only
		bool                       g_holsterNamesRead = false;

		void ReadHolsterNames()
		{
			g_holsterNamesRead = true;
			wchar_t buf[2048];
			const std::filesystem::path ini = g_dllDir / L"WastelandWardrobe.ini";
			GetPrivateProfileStringW(L"Weapons", L"HolsterNodes", L"VHWWeapon, WeaponRifleBone, WeaponPistolUp, WeaponMelee1H, WeaponMelee2H", buf, 2048,
				ini.c_str());
			char out[4096];
			const int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, out, sizeof(out), nullptr, nullptr);
			std::string list = n > 0 ? std::string(out) : std::string();
			if (const auto semi = list.find(';'); semi != std::string::npos)
				list.resize(semi);
			std::string names;
			std::size_t at = 0;
			while (at <= list.size()) {
				std::size_t comma = list.find(',', at);
				if (comma == std::string::npos)
					comma = list.size();
				const std::string one = Trim(list.substr(at, comma - at));
				// never the hands, the body or the skeleton root
				if (!one.empty() && Lower(one) != "weapon" && Lower(one) != "pelvis" && Lower(one).find("thigh") == std::string::npos &&
					Lower(one).find("spine") == std::string::npos && Lower(one) != "root" && Lower(one) != "com") {
					g_holsterNames.emplace_back(one.c_str());
					names += (names.empty() ? "" : ", ") + one;
				}
				at = comma + 1;
			}
			_MESSAGE("weapons: holster nodes %s", names.empty() ? "(none - HolsterNodes in the ini is empty)" : names.c_str());
		}

		// sets the culled flag on every node with one of the names; returns how many changed
		int CullHolsters(RE::NiAVObject * o, bool hide, int depth)
		{
			if (!o || depth > 96)
				return 0;
			int n = 0;
			for (const auto & name : g_holsterNames)
				if (o->name == name) {
					if (o->GetAppCulled() != hide) {
						o->SetAppCulled(hide);
						++n;
					}
					break;
				}
			if (RE::NiNode * node = o->IsNode())
				for (auto & child : node->children)
					n += CullHolsters(child.get(), hide, depth + 1);
			return n;
		}
	}

	bool HolsterHidden(std::uint32_t id)
	{
		std::lock_guard lk(g_holsterLock);
		return g_holsterHide.contains(id);
	}

	void SetHolsterHidden(std::uint32_t id, bool hide)
	{
		{
			std::lock_guard lk(g_holsterLock);
			if (hide) {
				g_holsterHide.insert(id);
				g_holsterShowAgain.erase(id);
			} else if (g_holsterHide.erase(id))
				g_holsterShowAgain.insert(id);
			g_holsterAny = !g_holsterHide.empty() || !g_holsterShowAgain.empty();
		}
		_MESSAGE("weapons: %08X holstered weapons %s", id, hide ? "hidden" : "shown");
	}

	bool HolsterTickWanted() { return g_holsterAny.load(); }

	bool HolsterBusy()
	{
		if (!g_holsterAny.load())
			return false;
		const ULONGLONG run = LastRebuildRun();
		return run && GetTickCount64() - run < 3000;	// a redraw makes a new body: hide its holsters at once
	}

	void HolsterTick()
	{
		if (!g_holsterNamesRead)
			ReadHolsterNames();
		if (const auto * ui = RE::UI::GetSingleton(); !ui || ui->GetMenuOpen("LoadingMenu"))
			return;	// bodies come and go while loading
		std::vector<std::uint32_t> hide, show;
		{
			std::lock_guard lk(g_holsterLock);
			hide.assign(g_holsterHide.begin(), g_holsterHide.end());
			show.assign(g_holsterShowAgain.begin(), g_holsterShowAgain.end());
			g_holsterShowAgain.clear();
			g_holsterAny = !g_holsterHide.empty();
		}
		if (g_holsterNames.empty())
			return;
		static int told = 40;
		auto run = [](std::uint32_t id, bool h) {
			RE::Actor * a = ActorByID(id);
			if (!a)
				return;
			RE::NiAVObject * root = a->Get3D(false);	// the body (holsters are not in the first person arms)
			const int n = root ? CullHolsters(root, h, 0) : 0;
			if (n && told > 0) {
				--told;
				_MESSAGE("weapons: %08X %d holster node(s) %s", id, n, h ? "hidden" : "shown again");
			}
		};
		for (std::uint32_t id : show)
			run(id, false);
		for (std::uint32_t id : hide)
			run(id, true);
	}

	std::vector<std::uint32_t> DressedIDs()
	{
		std::vector<std::uint32_t> out;
		std::lock_guard lk(g_lookLock);
		for (auto & [id, l] : g_looks)
			if (id != kPlayerID)
				out.push_back(id);
		return out;
	}

	// ------------------------------------------------------------------ who the game drew since the load (2.14)
	// A Nexus user got a weapon that wouldn't fire (and a crash) after loading a save, fixed by re-equipping. After a
	// load the wardrobe used to rebuild the whole body of everyone it dressed, though the game had already drawn
	// them with their look through our hook (the co-save is read before the bodies are built). A full body reset
	// right after a load, with a weapon out, is what broke the weapon. Now the hook notes everyone it drew with a
	// look, and after a load only people it did NOT draw are redrawn, once the loading screen is gone.
	namespace
	{
		constexpr std::uint32_t    kDrawnMax = 256;
		std::atomic<std::uint32_t> g_drawnIDs[kDrawnMax];	// zero at start (static storage)
		std::atomic<std::uint32_t> g_drawnCount{ 0 };
		std::atomic<bool>          g_loadCheck{ false };	// waiting to check who still needs a redraw after a load
		ULONGLONG                  g_loadCheckAt = 0;	// main thread only: when the loading screen was seen gone

		bool WasDrawn(std::uint32_t id)
		{
			const std::uint32_t n = std::min(g_drawnCount.load(), kDrawnMax);
			for (std::uint32_t i = 0; i < n; ++i)
				if (g_drawnIDs[i].load() == id)
					return true;
			return false;
		}

		// called from the hook (any thread): no locks, no allocation
		void MarkDrawn(std::uint32_t id)
		{
			if (!id || WasDrawn(id))
				return;
			const std::uint32_t i = g_drawnCount.fetch_add(1);
			if (i < kDrawnMax)
				g_drawnIDs[i].store(id);
			else
				g_drawnCount.store(kDrawnMax);
		}
	}

	// 2.15: when the game last put the skin on someone's freshly cleared body (hook site A), any thread, lock-free. The
	// weapon fire point fix waits for this: only then is the old body (and the old weapon model) gone.
	namespace
	{
		constexpr std::uint32_t    kBuiltMax = 32;
		std::atomic<std::uint32_t> g_builtIDs[kBuiltMax];
		std::atomic<ULONGLONG>     g_builtAt[kBuiltMax];
		std::atomic<std::uint32_t> g_builtNext{ 0 };

		void NoteSkinBuilt(std::uint32_t id)
		{
			if (!id)
				return;
			const ULONGLONG t = GetTickCount64();
			for (std::uint32_t i = 0; i < kBuiltMax; ++i)
				if (g_builtIDs[i].load() == id) {
					g_builtAt[i].store(t);
					return;
				}
			const std::uint32_t i = g_builtNext.fetch_add(1) % kBuiltMax;
			g_builtAt[i].store(t);
			g_builtIDs[i].store(id);
		}

		ULONGLONG SkinBuiltAt(std::uint32_t id)
		{
			for (std::uint32_t i = 0; i < kBuiltMax; ++i)
				if (g_builtIDs[i].load() == id)
					return g_builtAt[i].load();
			return 0;
		}
	}

	// 2.15: counts loads / new games, so work queued before one is dropped after it (Fable review item 3)
	std::atomic<std::uint32_t> g_loadGen{ 0 };
	void DropPendingRebuilds();	// below, with the rebuild queue

	void ForgetDrawn()
	{
		++g_loadGen;
		DropPendingRebuilds();
		g_loadCheck = false;
		g_drawnCount = 0;
		for (auto & d : g_drawnIDs)
			d.store(0);
	}

	bool WeaponOut(RE::Actor * a)
	{
		return a && static_cast<const RE::ActorState &>(*a).GetWeaponMagicDrawn();
	}

	// Looks stay while an NPC is unloaded (they come back when the NPC does). Dropped: dead NPCs, and run-time NPCs
	// (FF......) whose ID now belongs to someone with another name (the game reuses those IDs).
	void PruneLooks(const char * why)
	{
		std::vector<std::uint32_t> drop;
		for (std::uint32_t id : DressedIDs()) {
			RE::Actor * a = ActorByID(id);
			if (!a)
				continue;	// not in memory now (unloaded): kept
			bool gone = a->IsDead(false);
			if (!gone && (id >> 24) == 0xFF) {
				std::string was;
				{
					std::lock_guard lk(g_lookLock);
					if (auto it = g_lookNames.find(id); it != g_lookNames.end())
						was = it->second;
				}
				gone = !was.empty() && was != ActorName(a);
			}
			if (gone)
				drop.push_back(id);
		}
		{
			std::vector<std::uint32_t> holsters;
			{
				std::lock_guard lk(g_holsterLock);
				holsters.assign(g_holsterHide.begin(), g_holsterHide.end());
			}
			for (std::uint32_t id : holsters)
				if (id != kPlayerID)
					if (RE::Actor * a = ActorByID(id); a && a->IsDead(false)) {
						std::lock_guard lk(g_holsterLock);
						g_holsterHide.erase(id);
						g_holsterAny = !g_holsterHide.empty() || !g_holsterShowAgain.empty();
					}
		}
		if (drop.empty())
			return;
		{
			std::lock_guard lk(g_lookLock);
			for (auto id : drop) {
				g_looks.erase(id);
				g_lookNames.erase(id);
			}
		}
		_MESSAGE("looks: %zu NPC look(s) dropped (%s: dead, or the ID is someone else now)", drop.size(), why);
		Publish();
	}

	void ClearAllLooks()
	{
		{
			std::lock_guard lk(g_lookLock);
			g_looks.clear();
			g_lookNames.clear();
			g_previewID = 0;
		}
		{
			std::lock_guard lk(g_holsterLock);	// 2.3 (the old game's nodes are gone with it)
			g_holsterHide.clear();
			g_holsterShowAgain.clear();
			g_holsterAny = false;
		}
		Publish();
	}

	void Republish() { Publish(); }

	// 2.14: after a load nothing is redrawn at once (see "who the game drew since the load")
	void RebuildAllLooks()
	{
		g_loadCheck = true;
	}

	bool LoadCheckWanted() { return g_loadCheck.load(); }

	// main thread: once the loading screen has been gone 2 s, redraw only dressed people the game didn't draw
	void LoadCheckTick()
	{
		if (!g_loadCheck.load())
			return;
		if (const auto * ui = RE::UI::GetSingleton(); !ui || ui->GetMenuOpen("LoadingMenu")) {
			g_loadCheckAt = 0;
			return;
		}
		const ULONGLONG t = GetTickCount64();
		if (!g_loadCheckAt) {
			g_loadCheckAt = t;
			return;
		}
		if (t - g_loadCheckAt < 2000)
			return;
		g_loadCheck = false;
		g_loadCheckAt = 0;
		std::vector<std::uint32_t> ids;
		{
			std::lock_guard lk(g_lookLock);
			for (auto & [id, l] : g_looks)
				if (l.enabled && !l.Empty())
					ids.push_back(id);
		}
		std::size_t drawn = 0, notLoaded = 0, redraw = 0;
		std::vector<RE::Actor *> recheck;	// main thread, used below in this same call
		for (auto id : ids) {
			RE::Actor * a = ActorByID(id);
			if (!a || !a->Get3D()) {
				++notLoaded;	// the look shows when they load
				continue;
			}
			if (WasDrawn(id)) {
				++drawn;
				if (id != kPlayerID)
					recheck.push_back(a);	// 2.15: HHS heels (redrawn people get it after their redraw)
				continue;
			}
			if (ActorInPowerArmor(a))
				continue;
			_MESSAGE("load: %08X was not drawn with the look - redrawn%s", id, WeaponOut(a) ? " (weapon out)" : "");
			RequestRebuild(id, 0xFFFFFFFFu);
			++redraw;
		}
		_MESSAGE("load: CHECK %zu dressed: %zu drawn by the game (no redraw), %zu redrawn, %zu not loaded", ids.size(), drawn, redraw, notLoaded);
		// 2.15: High Heel System - in testing, heels stayed flat after a load until HHS's MCM "enable player" was toggled.
		// The player always (look or not), and dressed NPCs the game drew; anyone redrawn below gets it after the redraw.
		HhsRecheck(RE::PlayerCharacter::GetSingleton(), "2 s after the load");
		for (RE::Actor * a : recheck)
			HhsRecheck(a, "2 s after the load");
		if (redraw)
			FlushRebuild(true);
	}

	bool ActorInPowerArmor(RE::Actor * a) { return a && RE::PowerArmor::ActorInPowerArmor(*a); }

	bool InPowerArmor() { return ActorInPowerArmor(RE::PlayerCharacter::GetSingleton()); }

	std::vector<RE::TESObjectARMO *> WornArmor(RE::Actor * actor)
	{
		std::vector<RE::TESObjectARMO *> out;
		auto * inv = actor ? actor->inventoryList : nullptr;
		if (!inv)
			return out;
		inv->rwLock.lock_read();
		for (auto & item : inv->data) {
			RE::TESObjectARMO * a = AsArmor(item.object);
			if (!a || (a->formFlags & 0x4) != 0)
				continue;
			const std::uint32_t slots = a->bipedModelData.bipedObjectSlots;
			if (slots == 0 || slots == Slot(60))
				continue;
			for (auto * s = item.stackData.get(); s; s = s->nextStack.get())
				if (s->IsEquipped()) {
					out.push_back(a);
					break;
				}
		}
		inv->rwLock.unlock_read();
		return out;
	}

	// ------------------------------------------------------------------ console commands (Script form, compiled and run at once)
	bool RunConsole(const std::string & text, RE::TESObjectREFR * ref)
	{
		auto factories = RE::IFormFactory::GetFormFactories();
		RE::IFormFactory * f = factories[std::to_underlying(RE::ENUM_FORM_ID::kSCPT)];
		RE::TESForm * form = f ? f->DoCreate() : nullptr;
		if (!form) {
			_MESSAGE("console: could not make a script for \"%s\"", text.c_str());
			return false;
		}
		auto * script = static_cast<RE::Script *>(form);
		script->SetText(text);
		alignas(16) static std::uint8_t compiler[0x400];	// the game's script compiler keeps no state between calls
		std::memset(compiler, 0, sizeof(compiler));
		script->CompileAndRun(reinterpret_cast<RE::ScriptCompiler *>(compiler), RE::COMPILER_NAME::kSystemWindow, ref);
		delete script;
		_MESSAGE("console: %s%s%s", ref ? FormLabel(ref).c_str() : "", ref ? " " : "", text.c_str());
		return true;
	}

	// 2.6: Faster HDT-SMP (FSMP) loses the hair's physics when the body is rebuilt and the head is kept (user report:
	// hiding NECK / OUTFIT stopped hair physics, a later EYES / HEAD change brought it back). With an SMP plugin loaded
	// every redraw rebuilds the head too.
	std::atomic<bool> g_redrawHead{ false };

	// ------------------------------------------------------------------ rebuild (Reset3D through the task queue)
	namespace
	{
		// 2.2: what is waiting to be redrawn for one actor. `base` = what was on screen before the first change of
		// this batch, so a change that is undone before the redraw (hover an item and leave it) draws nothing.
		struct Pending
		{
			std::uint32_t slots = 0;
			bool          forced = false;	// no base known (game load): always redraw
			Look          base;
		};
		std::mutex                              g_rebuildLock;
		std::map<std::uint32_t, Pending>        g_rebuildSlots;	// ref ID -> what to redraw
		ULONGLONG                               g_lastChange = 0;
		std::atomic<bool>                       g_rebuildQueued{ false };
		std::atomic<ULONGLONG>                  g_lastRebuildRun{ 0 };
		std::atomic<ULONGLONG>                  g_lastBipedBuild{ 0 };
		std::atomic<std::uint32_t>              g_lastRebuildID{ 0 };	// whose body FREEZE waits for

		// what the hook draws for this actor now (the preview if there is one)
		Look DrawnLook(std::uint32_t id)
		{
			std::lock_guard lk(g_lookLock);
			if (g_previewID == id)
				return g_preview;
			auto it = g_looks.find(id);
			return it != g_looks.end() ? it->second : Look();
		}
	}

	ULONGLONG LastRebuildRun() { return g_lastRebuildRun.load(); }
	ULONGLONG LastBipedBuild() { return g_lastBipedBuild.load(); }

	void RequestRebuild(std::uint32_t id, std::uint32_t changedSlots, const Look * drawnBefore)
	{
		if (!changedSlots)
			return;
		std::lock_guard lk(g_rebuildLock);
		auto [it, isNew] = g_rebuildSlots.try_emplace(id);
		Pending & p = it->second;
		if (isNew) {
			if (drawnBefore)
				p.base = *drawnBefore;
			else
				p.forced = true;
		} else if (!drawnBefore)
			p.forced = true;
		p.slots |= changedSlots;
		g_lastChange = GetTickCount64();
	}

	// 2.15: before a load / new game - a redraw asked for in the old game must not run in the new one
	void DropPendingRebuilds()
	{
		std::size_t n = 0;
		{
			std::lock_guard lk(g_rebuildLock);
			n = g_rebuildSlots.size();
			g_rebuildSlots.clear();
		}
		if (n)
			_MESSAGE("rebuild: %zu waiting redraw(s) dropped (loading)", n);
	}

	void RebuildSoon()
	{
		std::lock_guard lk(g_rebuildLock);
		g_lastChange = 0;	// 2.3: the next flush doesn't wait RebuildDelayMs (the mouse already rested HoverPreviewMs)
	}

	bool RebuildPending()
	{
		std::lock_guard lk(g_rebuildLock);
		return !g_rebuildSlots.empty() || g_rebuildQueued.load();
	}

	void FlushRebuild(bool now, bool waitBody)
	{
		std::map<std::uint32_t, Pending> todo;
		{
			std::lock_guard lk(g_rebuildLock);
			if (g_rebuildSlots.empty() || g_rebuildQueued.load())
				return;
			const ULONGLONG t = GetTickCount64();
			if (!now && t - g_lastChange < static_cast<ULONGLONG>(g_set.rebuildDelayMs))
				return;
			// 2.2: the last body is still loading - wait for it (up to 1 s), a second reset now makes the blink longer.
			// 2.15: also when FREEZE flushes at once every frame (waitBody): two full reloads must not overlap (Fable 5)
			if (!now || waitBody) {
				const ULONGLONG run = g_lastRebuildRun.load();
				if (run && g_lastBipedBuild.load() < run && t - run < 1000)
					return;
			}
			todo.swap(g_rebuildSlots);
			g_rebuildQueued = true;
		}
		const auto * task = F4SE::GetTaskInterface();
		if (!task) {
			g_rebuildQueued = false;
			return;
		}
		const std::uint32_t gen = g_loadGen.load();
		task->AddTask([todo, gen]() {
			MainWork mw;
			static std::atomic<bool> told{ false };
			if (!told.exchange(true))
				_MESSAGE("rebuild: F4SE tasks run on thread %lu now", GetCurrentThreadId());
			if (gen != g_loadGen.load()) {	// 2.15: queued before a load: these people belong to the old game
				_MESSAGE("rebuild: %zu redraw(s) from before the load skipped", todo.size());
				g_rebuildQueued = false;
				return;
			}
			if (g_publishOnMain.exchange(false))
				Publish();	// 2.0: make the shown (styled) items the menu asked for, here on the main thread
			for (auto & [id, p] : todo) {
				std::uint32_t slots = p.slots;
				if (!p.forced) {
					slots = Changed(p.base, DrawnLook(id));	// 2.2: only what differs from what is on screen
					if (!slots) {
						_MESSAGE("rebuild: %08X skipped (back to what is on screen)", id);
						continue;
					}
				}
				RE::Actor * a = ActorByID(id);
				if (!a || !a->Get3D())
					continue;
				if (ActorInPowerArmor(a))
					continue;	// 2.2: the frame is drawn, looks don't show: a redraw would only blink
				// 2.15: a run-time NPC (FF......) whose ID now belongs to someone else: drop the old look, don't redraw
				if ((id >> 24) == 0xFF) {
					std::string was;
					{
						std::lock_guard lk(g_lookLock);
						if (auto it = g_lookNames.find(id); it != g_lookNames.end())
							was = it->second;
					}
					if (!was.empty() && was != ActorName(a)) {
						_MESSAGE("rebuild: %08X is someone else now (was %s) - not redrawn", id, was.c_str());
						PruneLooks("redraw");
						continue;
					}
				}
				// 2.15: not in the middle of a shot, swing or draw - wait (up to 3 s), the menu / next flush tries again
				{
					static std::map<std::uint32_t, ULONGLONG> waiting;	// main thread only: since when it waits
					if (MidAttack(a)) {
						const ULONGLONG t = GetTickCount64();
						auto [w, fresh] = waiting.try_emplace(id, t);
						if (t - w->second < 3000) {
							if (fresh)
								_MESSAGE("rebuild: %08X is mid-attack - redraw waits", id);
							RequestRebuild(id, p.slots, p.forced ? nullptr : &p.base);
							continue;
						}
						_MESSAGE("rebuild: %08X still mid-attack after 3 s - redrawn anyway", id);
					}
					waiting.erase(id);
				}
				// 0xC = leave the head alone (faster, no face flicker); hats and hair need the head rebuilt too
				const std::uint32_t exclude = (g_redrawHead.load() || (slots & kHeadSlots)) ? 0u : 0xCu;
				g_logBudget = 4000;
				g_lastRebuildID = id;
				g_lastRebuildRun = GetTickCount64();
				const bool weapon = WeaponOut(a);
				// 2.15: the game keeps the weapon's fire point as a plain pointer into the weapon model and only fills it
				// when it is empty. The full reload below replaces that model, so empty it now and fill it again from the
				// new model once the body is back (FirePointTick). Before, the muzzle flash came out below the gun and
				// firing on could crash (Nexus report).
				const std::size_t cleared = ClearFirePoints(a);
				a->Reset3D(true, 0, true, exclude);
				QueueFirePointFix(id);
				_MESSAGE("rebuild: %08X 3D (slots %s, head %s%s, %zu fire point(s) cleared)", id, SlotList(slots).c_str(), exclude ? "kept" : "too",
					weapon ? ", weapon out" : "", cleared);
			}
			g_rebuildQueued = false;
			bool again;
			{
				std::lock_guard lk(g_rebuildLock);
				again = !g_rebuildSlots.empty();
			}
			if (again && !MenuOpen())
				FlushRebuild(true);	// a change came in while this one was queued (the menu flushes on its own)
		});
	}

	// ------------------------------------------------------------------ the hook (OG 1.10.163 addresses)
	namespace
	{
		constexpr std::uintptr_t kAddToBiped = 0x332AC0;
		struct Site
		{
			char           name;
			std::uintptr_t offset;
			const char *   what;
		};
		constexpr Site kSites[] = {
			{ 'A', 0x1BE841, "skin on a cleared biped" },
			{ 'B', 0x5B93A1, "NPC worn item" },
			{ 'C', 0x421B38, "inventory worn item" },
			{ 'D', 0x4288D0, "inventory worn item (2)" },
		};
		constexpr std::uint8_t kAddToBipedStart[] = { 0x4C, 0x89, 0x44, 0x24, 0x18, 0x48, 0x89, 0x54, 0x24, 0x10 };

		using AddToBiped_t = void(RE::BGSObjectInstance *, RE::TESRace *, RE::BSTSmartPointer<RE::BipedAnim> *, std::int32_t, std::uint16_t);
		AddToBiped_t * g_addToBiped = nullptr;
		// 2.0: what each call site called before us: the game's function, or another mod's hook already there (chained)
		AddToBiped_t * g_next[4] = {};
		template <char SITE>
		AddToBiped_t * Next() { return g_next[SITE - 'A'] ? g_next[SITE - 'A'] : g_addToBiped; }

		// PlayerCamera::ForceThirdPerson / ForceFirstPerson (what Game.ForceThirdPerson() calls) and the ARMA race test
		constexpr std::uintptr_t kForceThird = 0x124A520;
		constexpr std::uintptr_t kForceFirst = 0x124A230;
		constexpr std::uintptr_t kArmaRace = 0x32EB00;
		constexpr std::uint8_t   kForceThirdStart[] = { 0x40, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xF9 };
		constexpr std::uint8_t   kForceFirstStart[] = { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9 };
		constexpr std::uint8_t   kArmaRaceStart[] = { 0x4C, 0x8B, 0xC9, 0x48, 0x39, 0x51, 0x28, 0x75, 0x03, 0xB0, 0x01, 0xC3 };
		using CameraFn_t = void(RE::PlayerCamera *);
		using ArmaRace_t = bool(RE::TESObjectARMA *, RE::TESRace *);
		CameraFn_t * g_forceThird = nullptr;
		CameraFn_t * g_forceFirst = nullptr;
		ArmaRace_t * g_armaRace = nullptr;

		struct ReaderGuard
		{
			ReaderGuard() { g_readers.fetch_add(1); }
			~ReaderGuard() { g_readers.fetch_sub(1); }
		};

		const char * WhichBiped(RE::BipedAnim * b)
		{
			auto * p = RE::PlayerCharacter::GetSingleton();
			if (!p || !b)
				return "?";
			if (b == p->biped.get())
				return "3rd";
			if (b == p->firstPersonBipedAnim.get())
				return "1st";
			return "other";
		}

		void LogCall(char site, const char * action, RE::BGSObjectInstance * item, RE::BipedAnim * b)
		{
			if (!g_set.logCalls || g_logBudget.fetch_sub(1) <= 0)
				return;
			RE::TESForm * form = item ? item->object : nullptr;
			RE::TESObjectARMO * armo = AsArmor(form);
			_MESSAGE("[%c] %-4s %s slots %s | %s | thread %lu", site, action, FormLabel(form).c_str(),
				armo ? SlotList(armo->bipedModelData.bipedObjectSlots).c_str() : "-", WhichBiped(b), static_cast<unsigned long>(GetCurrentThreadId()));
		}

		void AddShown(const Entry * e, RE::TESRace * race, RE::BSTSmartPointer<RE::BipedAnim> * biped, std::int32_t female)
		{
			for (std::uint32_t i = 0; i < e->count; ++i) {
				RE::TESObjectARMO * armo = e->show[i];
				RE::BGSObjectInstance inst(armo, e->inst[i]);	// with template data: as a real one; without: the base data
				std::uint16_t idx = armo->armorData.index;
				if (auto * data = inst.instanceData.get())
					idx = static_cast<RE::TESObjectARMO::InstanceData *>(data)->index;
				LogCall('A', "ADD", &inst, biped ? biped->get() : nullptr);
				g_addToBiped(&inst, race, biped, female, idx);
			}
		}

		template <char SITE>
		void Hook(RE::BGSObjectInstance * item, RE::TESRace * race, RE::BSTSmartPointer<RE::BipedAnim> * biped, std::int32_t female, std::uint16_t idx)
		{
			RE::BipedAnim * b = biped ? biped->get() : nullptr;
			if (!b) {
				Next<SITE>()(item, race, biped, female, idx);
				return;
			}
			auto ref = b->actorRef.get();
			const std::uint32_t refID = ref ? ref->GetFormID() : 0;
			if constexpr (SITE == 'A') {
				if (refID && refID == g_lastRebuildID.load())
					g_lastBipedBuild = GetTickCount64();	// FREEZE waits for this body before stopping time again
				NoteSkinBuilt(refID);	// 2.15: the weapon fire point fix waits for the new body
			}
			ReaderGuard guard;
			const Snapshot * snap = g_snap.load();
			const Entry * e = snap && refID ? snap->Find(refID) : nullptr;
			if (e) {
				// power armor: the frame is what you see
				if (e->isPlayer)
					e = InPowerArmor() ? nullptr : e;
				else if (ref->GetFormType() != RE::ENUM_FORM_ID::kACHR || ActorInPowerArmor(static_cast<RE::Actor *>(ref.get())))
					e = nullptr;
			}
			if (!e) {
				Next<SITE>()(item, race, biped, female, idx);
				return;
			}
			if (const auto * pc = RE::PlayerCharacter::GetSingleton(); !e->isPlayer || !pc || b != pc->firstPersonBipedAnim.get())
				MarkDrawn(refID);	// 2.14: drawn with the look (the body, not the first person arms)
			if constexpr (SITE == 'A') {
				LogCall(SITE, "skin", item, b);
				Next<SITE>()(item, race, biped, female, idx);
				AddShown(e, race, biped, female);
			} else {
				RE::TESObjectARMO * armo = AsArmor(item ? item->object : nullptr);
				// a real playable armor is not drawn when any of its slots is hidden or used by a shown item.
				// Non-playable armor (skins, effects) and other forms pass through untouched.
				if (armo && (armo->formFlags & 0x4) == 0 && (armo->bipedModelData.bipedObjectSlots & e->skip) != 0) {
					LogCall(SITE, "SKIP", item, b);
					return;
				}
				LogCall(SITE, "pass", item, b);
				Next<SITE>()(item, race, biped, female, idx);
			}
		}

		// ---------------------------------------------------------------- hair (2.0)
		// When the head is built, the game asks a small function for the slots the actor's WORN items cover (from the
		// inventory, not from what is drawn) and hides the hair / head part segments under them (Hair Top 30, Hair
		// Long 31...). So a hidden real helmet still hid the hair and a shown helmet didn't. Our version of that call:
		// the game's answer, minus the slots of real items that aren't drawn, plus the slots of shown items.
		// NG / AE (2.1): see InstallHairNGAE. In OG that "small function" is inlined in the head part display function (0x3FECB0): the
		// slots are ORed into a local (rsp+0xA0) and read at 0x3FEF38. Two jumps out to stubs: one at 0x3FEE66 (start
		// of the slot work, rbx = the actor) notes the actor, one at 0x3FEF38 changes the slots before they are read.
		thread_local RE::TESObjectREFR * t_hairRef = nullptr;

		void AdjustHairMask(RE::TESObjectREFR * ref, std::uint32_t * mask)
		{
			if (!ref || !mask)
				return;
			ReaderGuard guard;
			const Snapshot * snap = g_snap.load();
			const Entry *    e = snap ? snap->Find(ref->GetFormID()) : nullptr;
			if (!e)
				return;
			if (e->isPlayer ? InPowerArmor() : (ref->GetFormType() != RE::ENUM_FORM_ID::kACHR || ActorInPowerArmor(static_cast<RE::Actor *>(ref))))
				return;
			std::uint32_t shown = 0;
			for (std::uint32_t i = 0; i < e->count; ++i)
				if (e->show[i])
					shown |= e->show[i]->bipedModelData.bipedObjectSlots;
			const std::uint32_t before = *mask;
			*mask = (before & ~e->skip) | shown;
			static std::atomic<int> told{ 20 };
			if (before != *mask && told.fetch_sub(1) > 0)
				_MESSAGE("hair: %08X worn slots %s -> drawn slots %s", ref->GetFormID(), SlotList(before).c_str(), SlotList(*mask).c_str());
		}

		void HairStart(RE::TESObjectREFR * ref) { t_hairRef = ref; }

		void HairSlots(std::uint32_t * mask)
		{
			RE::TESObjectREFR * ref = t_hairRef;
			t_hairRef = nullptr;
			AdjustHairMask(ref, mask);
		}

		// the game's bytes at both places (OG 1.10.163) - anything else (another mod's patch) and the hair fix stays off
		constexpr std::uintptr_t kHairStartSite = 0x3FEE66;
		constexpr std::uint8_t   kHairStartBytes[] = { 0x4C, 0x8B, 0xB3, 0xF8, 0x00, 0x00, 0x00,	// mov r14, [rbx+0F8h]
			0x89, 0xAC, 0x24, 0xA0, 0x00, 0x00, 0x00 };	// mov [rsp+0A0h], ebp
		constexpr std::uintptr_t kHairReadSite = 0x3FEF38;
		constexpr std::uint8_t   kHairReadBytes[] = { 0x48, 0x8B, 0x5C, 0x24, 0x30,	// mov rbx, [rsp+30h]
			0x44, 0x8B, 0xAC, 0x24, 0xA0, 0x00, 0x00, 0x00 };	// mov r13d, [rsp+0A0h]

		std::string HexBytes(std::uintptr_t at, std::size_t n)
		{
			std::string out;
			char        b[4];
			for (std::size_t i = 0; i < n; ++i) {
				std::snprintf(b, sizeof(b), i ? " %02X" : "%02X", reinterpret_cast<const std::uint8_t *>(at)[i]);
				out += b;
			}
			return out;
		}

		// stub: [before] mov rax, fn / call rax [after] the moved game bytes, then jmp back
		std::uintptr_t MakeStub(REL::Trampoline & tramp, const std::vector<std::uint8_t> & before, void * fn, const std::uint8_t * moved,
			std::size_t movedLen, std::uintptr_t back)
		{
			std::vector<std::uint8_t> c = before;
			auto imm64 = [&c](std::uint64_t v) {
				for (int i = 0; i < 8; ++i)
					c.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
			};
			c.insert(c.end(), { 0x48, 0xB8 });	// mov rax, imm64
			imm64(reinterpret_cast<std::uint64_t>(fn));
			c.insert(c.end(), { 0xFF, 0xD0 });	// call rax
			c.insert(c.end(), moved, moved + movedLen);
			c.insert(c.end(), { 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 });	// jmp [rip+0]
			imm64(back);
			void * mem = tramp.allocate(c.size());
			std::memcpy(mem, c.data(), c.size());
			return reinterpret_cast<std::uintptr_t>(mem);
		}

		void InstallHairOG(REL::Trampoline & tramp)
		{
			const std::uintptr_t start = REL::Offset(kHairStartSite).address();
			const std::uintptr_t read = REL::Offset(kHairReadSite).address();
			const bool startOK = std::memcmp(reinterpret_cast<const void *>(start), kHairStartBytes, sizeof(kHairStartBytes)) == 0;
			const bool readOK = std::memcmp(reinterpret_cast<const void *>(read), kHairReadBytes, sizeof(kHairReadBytes)) == 0;
			if (!startOK || !readOK) {
				_MESSAGE("WARNING: the hair code isn't as expected (another mod may patch it) - hair follows real gear. %06X: %s / %06X: %s",
					static_cast<unsigned>(kHairStartSite), HexBytes(start, sizeof(kHairStartBytes)).c_str(), static_cast<unsigned>(kHairReadSite),
					HexBytes(read, sizeof(kHairReadBytes)).c_str());
				return;
			}
			// rsp is 16-aligned at both places and the game's own calls there use the same shadow space; rax, rcx,
			// rdx, r8-r11 and the flags are not live (each place follows or leads to a game call).
			const std::uintptr_t s1 = MakeStub(tramp, { 0x48, 0x8B, 0xCB },	// mov rcx, rbx (the actor)
				reinterpret_cast<void *>(&HairStart), kHairStartBytes, sizeof(kHairStartBytes), start + sizeof(kHairStartBytes));
			const std::uintptr_t s2 = MakeStub(tramp, { 0x48, 0x8D, 0x8C, 0x24, 0xA0, 0x00, 0x00, 0x00 },	// lea rcx, [rsp+0A0h] (the slots)
				reinterpret_cast<void *>(&HairSlots), kHairReadBytes, sizeof(kHairReadBytes), read + sizeof(kHairReadBytes));
			tramp.write_jmp<5>(start, s1);
			tramp.write_jmp<5>(read, s2);
			_MESSAGE("hooks: hair follows what is drawn (%06X, %06X)", static_cast<unsigned>(kHairStartSite), static_cast<unsigned>(kHairReadSite));
		}

		// ---------------------------------------------------------------- bone sizes (ARMA "scale modifiers")
		// Some outfits (Vault 111 suit, VTAW...) make arm / leg / spine bones bigger so they fit. The game takes them
		// from the first WORN item that has any (OG fn 0x5C2980, called for each worn inventory item: returns 0 =
		// found, stop). A hidden or replaced item must not size the body any more, and a shown item should, so for an
		// actor with a look: shown items are tried first, skipped real items are passed over.
		constexpr std::uintptr_t kScaleVisitor = 0x5C2980;
		constexpr std::uint8_t   kScaleVisitorStart[] = { 0x40, 0x53, 0x56, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x02 };
		using ScaleMap = RE::BSTHashMap<RE::BSFixedString, RE::NiPoint3>;
		struct ScaleCtx
		{
			ScaleMap **          map;
			RE::TESNPC *         npc;
			RE::TESObjectARMA ** arma;
		};
		struct InvItem
		{
			RE::TESForm * object;
			void *        stack;
		};

		bool TryScale(ScaleCtx * c, RE::TESObjectARMO * armo)
		{
			int sex = 0;
			if (c->npc && c->npc->GetFormType() == RE::ENUM_FORM_ID::kNPC_)
				sex = static_cast<int>(c->npc->GetSex()) == 1 ? 1 : 0;
			for (auto & ad : armo->modelArray) {
				RE::TESObjectARMA * arma = ad.armorAddon;
				if (!arma)
					continue;
				ScaleMap * m = arma->scaleModifiers[sex];
				if (c->map)
					*c->map = m;
				if (m) {
					if (c->arma)
						*c->arma = arma;
					return true;
				}
			}
			return false;
		}

		// the dressed actor whose inventory holds this item (few actors have a look; only checked for armor)
		const Entry * OwnerOf(const Snapshot * snap, const void * item)
		{
			for (std::uint32_t i = 0; snap && i < snap->count; ++i) {
				RE::Actor * a = ActorByID(snap->e[i].id);
				auto * inv = a ? a->inventoryList : nullptr;
				if (!inv || inv->data.empty())
					continue;
				const auto * b = &*inv->data.begin();
				if (item >= b && item < b + inv->data.size())
					return &snap->e[i];
			}
			return nullptr;
		}

		std::uint32_t ScaleVisitor(ScaleCtx * c, InvItem * item)
		{
			RE::TESObjectARMO * armo = item ? AsArmor(item->object) : nullptr;
			if (!c || !armo)
				return 1;
			ReaderGuard guard;
			const Snapshot * snap = g_snap.load();
			if (const Entry * e = snap && snap->count ? OwnerOf(snap, item) : nullptr) {
				for (std::uint32_t i = 0; i < e->count; ++i)
					if (TryScale(c, e->show[i]))
						return 0;	// a shown item sizes the body
				if ((armo->formFlags & 0x4) == 0 && (armo->bipedModelData.bipedObjectSlots & e->skip) != 0)
					return 1;	// hidden or replaced: as if not worn
			}
			return TryScale(c, armo) ? 0 : 1;
		}

		// where the call at a site goes now: the game's function, or (2.0) another mod's hook in its own DLL, which
		// we then call in its place (chained). 0 = not a call we can use.
		std::uintptr_t CallSiteTarget(std::uintptr_t site, std::uintptr_t target, char name)
		{
			const auto * p = reinterpret_cast<const std::uint8_t *>(site);
			if (p[0] != 0xE8)
				return 0;
			std::int32_t rel;
			std::memcpy(&rel, p + 1, 4);
			const std::uintptr_t dest = site + 5 + rel;
			if (dest == target)
				return dest;
			// a hook of another plugin goes to its trampoline, which jumps on into that plugin's DLL
			HMODULE m = nullptr;
			const HMODULE game = GetModuleHandleW(nullptr);
			std::uintptr_t code = dest;
			const auto * d = reinterpret_cast<const std::uint8_t *>(dest);
			MEMORY_BASIC_INFORMATION mbi{};
			if (!VirtualQuery(d, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT || !(mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)))
				return 0;
			if (d[0] == 0xFF && d[1] == 0x25) {	// jmp [rip+x]: a trampoline
				std::int32_t off;
				std::memcpy(&off, d + 2, 4);
				std::memcpy(&code, d + 6 + off, sizeof(code));
			}
			wchar_t file[MAX_PATH] = L"?";
			if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(code), &m) && m)
				GetModuleFileNameW(m, file, MAX_PATH);
			if (m == game) {
				_MESSAGE("call site %c: goes somewhere else in the game - not used", name);
				return 0;
			}
			_MESSAGE("call site %c: another mod already hooks it (%s) - chained, its hook still runs",
				name, std::filesystem::path(file).filename().string().c_str());
			return dest;
		}

		// ---------------------------------------------------------------- NG / AE (1.10.984, 1.11.x)
		// Address Library IDs (NG and AE share them), found in 1.11.240 and checked against 1.10.984's library. The
		// call sites are found at run time: each is the call to add-to-biped inside the function the ID names, so a
		// patch that moves code inside a function still works, and anything unexpected switches the wardrobe off.
		constexpr std::uint64_t kAddToBipedID = 2198529;	// AE 0x4629D0, NG 0x40E880
		struct SiteFn
		{
			char          name;
			std::uint64_t fnID;
			const char *  what;
		};
		constexpr SiteFn kSiteFns[] = {
			{ 'A', 2194346, "skin on a cleared biped" },	// AE 0x3593D0 (+0x38E)
			{ 'B', 2207455, "NPC worn item" },	// AE 0x659130 (+0x1AB)
			{ 'C', 2201344, "inventory worn item" },	// AE 0x5235E0 (+0x229); OG's site D is folded into this one
		};
		constexpr std::uint64_t kForceThirdID = 2248348, kForceFirstID = 2248340, kArmaRaceID = 2198456;
		constexpr std::uint8_t  kArmaRaceStartAE[] = { 0x48, 0x39, 0x51, 0x28 };
		// bone sizes: in NG / AE the game's per-item check is built into the function that sizes the body (no
		// separate function to replace). There, its "is this item worn" call is swapped for ours, which also says
		// "no" for a hidden or replaced real item. Shown items don't size the body there (they do in OG).
		constexpr std::uint64_t kBoneSizeFnID = 2207361;	// AE 0x651E20
		constexpr std::uint64_t kIsWornID = 2194086;	// AE 0x34A9F0
		using IsWorn_t = bool(InvItem *, std::uint32_t);
		IsWorn_t * g_isWorn = nullptr;

		bool WornForBoneSize(InvItem * item, std::uint32_t flags)
		{
			if (!g_isWorn(item, flags))
				return false;
			RE::TESObjectARMO * armo = item ? AsArmor(item->object) : nullptr;
			if (!armo || (armo->formFlags & 0x4) != 0)
				return true;
			ReaderGuard guard;
			const Snapshot * snap = g_snap.load();
			if (const Entry * e = snap && snap->count ? OwnerOf(snap, item) : nullptr)
				if ((armo->bipedModelData.bipedObjectSlots & e->skip) != 0)
					return false;	// hidden or replaced: as if not worn
			return true;
		}

		std::uintptr_t CallTarget(std::uintptr_t at)
		{
			std::int32_t rel;
			std::memcpy(&rel, reinterpret_cast<const void *>(at + 1), 4);
			return at + 5 + rel;
		}

		// calls (E8) to target in the first `len` bytes of the function
		std::vector<std::uintptr_t> CallsIn(std::uintptr_t fn, std::size_t len, std::uintptr_t target)
		{
			std::vector<std::uintptr_t> out;
			const auto * p = reinterpret_cast<const std::uint8_t *>(fn);
			for (std::size_t i = 0; i + 5 <= len; ++i)
				if (p[i] == 0xE8 && CallTarget(fn + i) == target)
					out.push_back(fn + i);
			return out;
		}

		// 1.9: REL::ID(id).address() closes the game when the ID isn't in this game's Address Library. Look first
		// (the library's own tables, read-only), so a missing ID only switches the wardrobe off with a log line.
		struct IDDBPeek : REL::IDDB
		{
			static bool Has(std::uint64_t id)
			{
				const auto * db = static_cast<const IDDBPeek *>(REL::IDDB::GetSingleton());
				if (!db)
					return false;
				const auto v0 = db->get_id2offset<REL::IDDB::MAPPING>();
				if (!v0.empty()) {
					const auto it = std::lower_bound(v0.begin(), v0.end(), id, [](const REL::IDDB::MAPPING & m, std::uint64_t v) { return m.id < v; });
					return it != v0.end() && it->id == id;
				}
				const auto v5 = db->get_id2offset<std::uint32_t>();
				return id < v5.size() && v5[id] != 0;
			}
		};

		std::uintptr_t IDAddress(std::uint64_t id)
		{
			if (!IDDBPeek::Has(id)) {
				_MESSAGE("ERROR: Address Library has no entry for ID %llu (this game version isn't supported yet)", static_cast<unsigned long long>(id));
				return 0;
			}
			return REL::ID(id).address();
		}

		// hair (2.1) on NG / AE: here the worn-slot work is NOT inlined - the head part display function (ID 2200988;
		// AE 1.11.240 0x506460, NG 1.10.984 0x4B2210) makes one call to a small function (ID 2201252; AE 0x51F530,
		// NG 0x4CB280) with (the actor, &slots, bool). That function ORs the biped slots of every worn inventory item
		// into the slots; the caller then hides hair segments by them. Checked in the AE 1.11.240 exe: that is the only
		// call to it anywhere, and the slots start at 0 before it. Our version of the call: the game's answer, then the
		// same AdjustHairMask as in OG.
		using WornSlots_t = void(RE::TESObjectREFR *, std::uint32_t *, bool);
		WornSlots_t * g_wornSlots = nullptr;

		void WornSlotsForHair(RE::TESObjectREFR * ref, std::uint32_t * mask, bool noBase)
		{
			g_wornSlots(ref, mask, noBase);
			AdjustHairMask(ref, mask);
		}

		constexpr std::uint64_t kHeadPartFnID = 2200988;
		constexpr std::uint64_t kWornSlotsFnID = 2201252;

		void InstallHairNGAE(REL::Trampoline & tramp)
		{
			const std::uintptr_t fn = IDAddress(kHeadPartFnID), slots = IDAddress(kWornSlotsFnID);
			if (!fn || !slots) {
				_MESSAGE("WARNING: hair code not found in this game version - hair follows real gear");
				return;
			}
			// sanity check on the small function: it reads the actor's inventory list (mov reg, [rcx+0F8h]) near its start
			bool invList = false;
			const auto * q = reinterpret_cast<const std::uint8_t *>(slots);
			for (int k = 0; k + 6 < 0x30 && !invList; ++k)
				invList = q[k] == 0x48 && q[k + 1] == 0x8B && (q[k + 2] & 0xC7) == 0x81 && q[k + 3] == 0xF8 && q[k + 4] == 0 && q[k + 5] == 0 && q[k + 6] == 0;
			const auto found = CallsIn(fn, 0x600, slots);
			const std::uintptr_t base = REX::FModule::GetExecutingModule().GetBaseAddress();
			if (!invList || found.size() != 1) {
				_MESSAGE("WARNING: the hair code isn't as expected (another mod may patch it) - hair follows real gear. %llX: %s, %zu call(s) in %llX",
					static_cast<unsigned long long>(slots - base), HexBytes(slots, 0x20).c_str(), found.size(), static_cast<unsigned long long>(fn - base));
				return;
			}
			g_wornSlots = reinterpret_cast<WornSlots_t *>(slots);
			tramp.write_call<5>(found[0], &WornSlotsForHair);
			_MESSAGE("hooks: hair follows what is drawn (%llX -> %llX)", static_cast<unsigned long long>(found[0] - base),
				static_cast<unsigned long long>(slots - base));
		}

		bool InstallHooksNGAE()
		{
			const std::uintptr_t target = IDAddress(kAddToBipedID);
			if (!target || std::memcmp(reinterpret_cast<const void *>(target), kAddToBipedStart, sizeof(kAddToBipedStart)) != 0) {
				_MESSAGE("ERROR: the add-to-biped function (ID %llu) doesn't look as expected - switched off", kAddToBipedID);
				return false;
			}
			std::uintptr_t sites[3] = {};
			for (int i = 0; i < 3; ++i) {
				const std::uintptr_t fn = IDAddress(kSiteFns[i].fnID);
				const auto found = fn ? CallsIn(fn, 0x800, target) : std::vector<std::uintptr_t>{};
				if (found.size() != 1) {
					_MESSAGE("ERROR: call site %c (%s, function ID %llu): %zu calls found, expected 1 - switched off", kSiteFns[i].name,
						kSiteFns[i].what, kSiteFns[i].fnID, found.size());
					return false;
				}
				sites[i] = found[0];
			}
			g_addToBiped = reinterpret_cast<AddToBiped_t *>(target);
			auto & tramp = REL::GetTrampoline();
			if (tramp.empty())
				tramp.create(1024);
			tramp.write_call<5>(sites[0], &Hook<'A'>);
			tramp.write_call<5>(sites[1], &Hook<'B'>);
			tramp.write_call<5>(sites[2], &Hook<'C'>);
			const std::uintptr_t base = REX::FModule::GetExecutingModule().GetBaseAddress();
			_MESSAGE("hooks: 3 call sites of add-to-biped (%llX, %llX, %llX)", static_cast<unsigned long long>(sites[0] - base),
				static_cast<unsigned long long>(sites[1] - base), static_cast<unsigned long long>(sites[2] - base));

			// bone sizes: the "worn?" call right before the "is it armor" test (cmp byte ptr [rax+1A], 1D)
			const std::uintptr_t isWorn = IDAddress(kIsWornID), boneFn = IDAddress(kBoneSizeFnID);
			std::uintptr_t at = 0;
			if (isWorn && boneFn)
				for (std::uintptr_t c : CallsIn(boneFn, 0x400, isWorn)) {
					const auto * p = reinterpret_cast<const std::uint8_t *>(c + 5);
					for (int k = 0; k < 40; ++k)
						if (p[k] == 0x80 && p[k + 1] == 0x78 && p[k + 2] == 0x1A && p[k + 3] == 0x1D) {
							at = c;
							break;
						}
					if (at)
						break;
				}
			if (at) {
				g_isWorn = reinterpret_cast<IsWorn_t *>(isWorn);
				tramp.write_call<5>(at, &WornForBoneSize);
				_MESSAGE("hooks: bone sizes skip hidden items (%llX)", static_cast<unsigned long long>(at - base));
			} else
				_MESSAGE("WARNING: the bone-size check wasn't found - hidden outfits may still size the body");

			// hair (2.1)
			InstallHairNGAE(tramp);
			return true;
		}

		template <class T, std::size_t N>
		T * CheckedFn(std::uintptr_t offset, const std::uint8_t (&start)[N], const char * what)
		{
			const std::uintptr_t a = REL::Offset(offset).address();
			if (std::memcmp(reinterpret_cast<const void *>(a), start, N) != 0) {
				_MESSAGE("WARNING: %s (%06X) doesn't look as expected - not used", what, static_cast<unsigned>(offset));
				return nullptr;
			}
			return reinterpret_cast<T *>(a);
		}
	}

	bool InstallHooks()
	{
		if (!REX::FModule::IsRuntimeOG())
			return InstallHooksNGAE();
		const std::uintptr_t target = REL::Offset(kAddToBiped).address();
		if (std::memcmp(reinterpret_cast<const void *>(target), kAddToBipedStart, sizeof(kAddToBipedStart)) != 0) {
			_MESSAGE("ERROR: the add-to-biped function doesn't look as expected - switched off");
			return false;
		}
		for (std::size_t i = 0; i < std::size(kSites); ++i) {
			const auto & s = kSites[i];
			const std::uintptr_t next = CallSiteTarget(REL::Offset(s.offset).address(), target, s.name);
			if (!next) {
				_MESSAGE("ERROR: call site %c (%06X) isn't the expected call (another mod may patch it) - switched off", s.name, static_cast<unsigned>(s.offset));
				return false;
			}
			g_next[i] = reinterpret_cast<AddToBiped_t *>(next);
		}
		g_addToBiped = reinterpret_cast<AddToBiped_t *>(target);

		auto & tramp = REL::GetTrampoline();
		if (tramp.empty())
			tramp.create(1024);
		tramp.write_call<5>(REL::Offset(kSites[0].offset).address(), &Hook<'A'>);
		tramp.write_call<5>(REL::Offset(kSites[1].offset).address(), &Hook<'B'>);
		tramp.write_call<5>(REL::Offset(kSites[2].offset).address(), &Hook<'C'>);
		tramp.write_call<5>(REL::Offset(kSites[3].offset).address(), &Hook<'D'>);
		_MESSAGE("hooks: 4 call sites of add-to-biped");

		// hair (2.0): the worn slots in the head part display function
		InstallHairOG(tramp);

		// bone sizes: our own copy of the game's small function replaces it (it is never called back)
		const std::uintptr_t visitor = REL::Offset(kScaleVisitor).address();
		if (std::memcmp(reinterpret_cast<const void *>(visitor), kScaleVisitorStart, sizeof(kScaleVisitorStart)) == 0) {
			tramp.write_jmp<5>(visitor, &ScaleVisitor);
			_MESSAGE("hooks: bone sizes follow what is drawn");
		} else
			_MESSAGE("WARNING: the bone-size function (%06X) doesn't look as expected (another mod may patch it) - hidden outfits may still size the body",
				static_cast<unsigned>(kScaleVisitor));
		return true;
	}

	// ------------------------------------------------------------------ weapon fire point (2.15)
	// Nexus report + in-game test: with a weapon drawn, after a few look changes the muzzle flash came out below the
	// gun, and firing on could crash. Our redraw is a full model reload (Reset3D: model + skin + scale), which also
	// replaces the weapon model. The game keeps each equipped weapon's fire point (EquippedWeaponData::fireNode, +0x30)
	// as a plain pointer into that model, and its weapon setup (OG 0xE6EE50, NG/AE ID 2232272; called by
	// Actor::AttachWeapon and ten other places) fills it ONLY when it is empty, then reads its position to work out
	// the fire locations. So after a reload it kept pointing into the freed old model. Now: empty it right before the
	// reload (the game handles an empty one, as for a holstered weapon), and once the new body is drawn, empty it again
	// and run that setup ourselves, twice (0.25 s and 1.5 s after the new skin), so the late weapon model is caught too.
	namespace
	{
		using WeaponSetup_t = void(RE::EquippedWeaponData *, RE::Actor *, const RE::BGSObjectInstance *, std::uint32_t);
		WeaponSetup_t * g_weaponSetup = nullptr;
		bool            g_weaponSetupLooked = false;	// main thread only

		constexpr std::uintptr_t kWeaponSetupOG = 0xE6EE50;
		constexpr std::uint8_t   kWeaponSetupStartOG[] = { 0x48, 0x8B, 0xC4, 0x44, 0x89, 0x48, 0x20, 0x57 };
		constexpr std::uint64_t  kWeaponSetupIDNGAE = 2232272;	// checked in the AE 1.11.240 exe (0xD30280)

		WeaponSetup_t * WeaponSetup()
		{
			if (g_weaponSetupLooked)
				return g_weaponSetup;
			g_weaponSetupLooked = true;
			std::uintptr_t fn = 0;
			if (REX::FModule::IsRuntimeOG()) {
				fn = REL::Offset(kWeaponSetupOG).address();
				if (std::memcmp(reinterpret_cast<const void *>(fn), kWeaponSetupStartOG, sizeof(kWeaponSetupStartOG)) != 0)
					fn = 0;
			} else
				fn = IDAddress(kWeaponSetupIDNGAE);
			// both: it must be the function that keeps a fire point that is already set:
			// mov rax, [reg+30h] / test rax, rax / jne (OG at +0xDF, AE at +0x173)
			bool shape = false;
			if (fn) {
				const auto * q = reinterpret_cast<const std::uint8_t *>(fn);
				for (int k = 0; k + 8 < 0x220 && !shape; ++k)
					shape = (q[k] == 0x48 || q[k] == 0x49) && q[k + 1] == 0x8B && (q[k + 2] & 0xF8) == 0x40 && (q[k + 2] & 7) != 4 && q[k + 3] == 0x30 &&
					        q[k + 4] == 0x48 && q[k + 5] == 0x85 && q[k + 6] == 0xC0 && q[k + 7] == 0x75;
			}
			const std::uintptr_t base = REX::FModule::GetExecutingModule().GetBaseAddress();
			if (!fn || !shape) {
				_MESSAGE("WARNING: the game's weapon setup isn't as expected - weapon fire points are only emptied before a redraw, "
						 "the game fills them again when the weapon is next drawn (%s)", fn ? HexBytes(fn, 0x10).c_str() : "not found");
				return nullptr;
			}
			g_weaponSetup = reinterpret_cast<WeaponSetup_t *>(fn);
			_MESSAGE("weapon: fire point setup found at %llX", static_cast<unsigned long long>(fn - base));
			return g_weaponSetup;
		}

		// 2.15 build 3: the muzzle flash. In-game test of build 2: fire points were set again (2 of 2 found), yet the
		// flash / smoke still came out a little below the gun. The game keeps a MuzzleFlash per equipped weapon
		// (EquippedWeaponData::muzzleFlash, +0x28). It is made on the first shot (OG 0xE781A0) and from then on reused:
		// it holds its own reference to the fire node it found then (MuzzleFlash +0x18, plus the flash art +0x10 and
		// light +0x20) and places the flash from that node's world position every frame (OG 0xFC7460). After our
		// redraw that node belongs to the old, no longer drawn weapon model. The game only gets rid of it when the
		// weapon's data goes away (EquippedWeaponData dtor: MuzzleFlash dtor OG 0xFC7180 / NG-AE ID 2236915, then
		// free). We do the same after a redraw; the next shot makes a fresh one on the new model.
		using MuzzleFlashDtor_t = void(RE::MuzzleFlash *);
		MuzzleFlashDtor_t * g_muzzleDtor = nullptr;
		bool                g_muzzleDtorLooked = false;	// main thread only

		constexpr std::uintptr_t kMuzzleDtorOG = 0xFC7180;
		constexpr std::uint64_t  kMuzzleDtorIDNGAE = 2236915;	// checked in the AE 1.11.240 exe (0xE3F2C0), same bytes
		// mov [rsp+10h], rbx / push rdi / sub rsp, 20h / mov rdx, [rcx+10h] / mov rbx, rcx / test rdx, rdx / je
		constexpr std::uint8_t kMuzzleDtorStart[] = { 0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20,
			0x48, 0x8B, 0x51, 0x10, 0x48, 0x8B, 0xD9, 0x48, 0x85, 0xD2, 0x74 };

		MuzzleFlashDtor_t * MuzzleDtor()
		{
			if (g_muzzleDtorLooked)
				return g_muzzleDtor;
			g_muzzleDtorLooked = true;
			const std::uintptr_t fn = REX::FModule::IsRuntimeOG() ? REL::Offset(kMuzzleDtorOG).address() : IDAddress(kMuzzleDtorIDNGAE);
			if (!fn || std::memcmp(reinterpret_cast<const void *>(fn), kMuzzleDtorStart, sizeof(kMuzzleDtorStart)) != 0) {
				_MESSAGE("WARNING: the game's muzzle flash cleanup isn't as expected - the muzzle flash may stay on the old model "
						 "after a redraw until the weapon is re-equipped (%s)", fn ? HexBytes(fn, 0x10).c_str() : "not found");
				return nullptr;
			}
			g_muzzleDtor = reinterpret_cast<MuzzleFlashDtor_t *>(fn);
			_MESSAGE("weapon: muzzle flash cleanup found at %llX",
				static_cast<unsigned long long>(fn - REX::FModule::GetExecutingModule().GetBaseAddress()));
			return g_muzzleDtor;
		}

		// main thread: what the game does when the weapon's data goes away; the next shot makes a new one
		bool DropMuzzleFlash(RE::EquippedWeaponData * d)
		{
			RE::MuzzleFlash * mf = d ? d->muzzleFlash : nullptr;
			MuzzleFlashDtor_t * dtor = mf ? MuzzleDtor() : nullptr;
			if (!dtor)
				return false;
			d->muzzleFlash = nullptr;
			dtor(mf);
			RE::free(mf);
			return true;
		}

		struct WeaponHold
		{
			RE::NiPointer<RE::EquippedItemData> data;
			RE::TESForm *                       object = nullptr;
			RE::TBO_InstanceData *              instance = nullptr;	// kept alive by the equipped item while we use it (main thread)
			std::uint32_t                       index = 0;
		};

		// the actor's equipped weapons (copied under the game's lock, used after it)
		std::vector<WeaponHold> EquippedWeapons(RE::Actor * a)
		{
			std::vector<WeaponHold> out;
			RE::AIProcess *            proc = a ? a->currentProcess : nullptr;
			RE::MiddleHighProcessData * mh = proc ? proc->middleHigh : nullptr;
			if (!mh)
				return out;
			mh->equippedItemsLock.lock();
			for (auto & it : mh->equippedItems)
				if (RE::EquippedItemData * d = it.data.get(); d && RE::fallout_cast<RE::EquippedWeaponData *>(d))
					out.push_back({ it.data, it.item.object, it.item.instanceData.get(), it.equipIndex.index });
			mh->equippedItemsLock.unlock();
			return out;
		}

		struct FireFix
		{
			std::uint32_t id = 0;
			ULONGLONG     resetAt = 0;
			int           pass = 0;
			std::uint32_t gen = 0;
		};
		std::vector<FireFix> g_fireFix;	// main thread only
		std::atomic<bool>    g_fireFixWanted{ false };

		// main thread: empty the fire points and let the game's setup find them in the model drawn now
		void RefreshFirePoints(RE::Actor * a, std::uint32_t id, const char * when)
		{
			WeaponSetup_t * setup = WeaponSetup();
			std::size_t n = 0, found = 0, flashes = 0;
			for (auto & w : EquippedWeapons(a)) {
				auto * d = static_cast<RE::EquippedWeaponData *>(w.data.get());
				if (DropMuzzleFlash(d))	// 2.15 build 3: made again on the next shot, from the new model
					++flashes;
				if (!setup || !w.object)
					continue;
				++n;
				d->fireNode = nullptr;
				const RE::BGSObjectInstance inst(w.object, w.instance);
				setup(d, a, &inst, w.index);
				if (d->fireNode)
					++found;
			}
			if (n)
				_MESSAGE("weapon: %08X fire point(s) set from the new model (%s): %zu of %zu found%s, %zu muzzle flash(es) reset", id, when,
					found, n, found < n ? " (melee or not attached yet: the game fills it when it attaches the weapon)" : "", flashes);
		}
	}

	bool MidAttack(RE::Actor * a)
	{
		for (auto & w : EquippedWeapons(a)) {
			const auto st = static_cast<RE::EquippedWeaponData *>(w.data.get())->attackState;
			if (st != RE::ATTACK_STATE_ENUM::kNone)
				return true;
		}
		return false;
	}

	std::size_t ClearFirePoints(RE::Actor * a)
	{
		std::size_t n = 0;
		for (auto & w : EquippedWeapons(a)) {
			auto * d = static_cast<RE::EquippedWeaponData *>(w.data.get());
			DropMuzzleFlash(d);	// 2.15 build 3: it holds the fire node of the model about to go
			if (d->fireNode) {
				d->fireNode = nullptr;
				++n;
			}
		}
		return n;
	}

	void QueueFirePointFix(std::uint32_t id)
	{
		std::erase_if(g_fireFix, [id](const FireFix & f) { return f.id == id; });
		g_fireFix.push_back({ id, GetTickCount64(), 0, g_loadGen.load() });
		g_fireFixWanted = true;
	}

	bool FirePointTickWanted() { return g_fireFixWanted.load(); }

	void FirePointTick()
	{
		const ULONGLONG t = GetTickCount64();
		for (auto it = g_fireFix.begin(); it != g_fireFix.end();) {
			bool done = false;
			if (it->gen != g_loadGen.load())
				done = true;	// a load came in between: the game set everyone up again
			else if (RE::Actor * a = ActorByID(it->id); !a || !a->Get3D()) {
				done = t - it->resetAt > 5000;	// unloaded: the game sets the weapon up when it comes back
			} else {
				const ULONGLONG built = SkinBuiltAt(it->id);
				if (built < it->resetAt) {
					if (t - it->resetAt > 5000) {	// no new body seen: fill it from whatever is drawn now
						RefreshFirePoints(a, it->id, "no new body seen in 5 s");
						HhsRecheck(a, "redraw, no new body seen in 5 s");	// 2.15
						done = true;
					}
				} else if ((it->pass == 0 && t - built >= 250) || (it->pass == 1 && t - built >= 1500)) {
					RefreshFirePoints(a, it->id, it->pass == 0 ? "0.25 s" : "1.5 s");
					if (it->pass == 1)
						HhsRecheck(a, "1.5 s after the redraw");	// 2.15: the new body is fully there by now
					done = ++it->pass >= 2;
				}
			}
			it = done ? g_fireFix.erase(it) : it + 1;
		}
		g_fireFixWanted = !g_fireFix.empty();
	}

	// ------------------------------------------------------------------ High Heel System (2.15, optional)
	// HHS (Nexus 39850) lifts the body by moving the skeleton's COM_Override node. In testing: after loading a save the heels
	// stayed flat until "enable player" was toggled in HHS's MCM; a Nexus user saw HHS not apply after LOOK changes. That
	// toggle makes HHS read the height from what is drawn on the body and set it again. HHS does the same for one person
	// whenever the game says that person's 3D has loaded (TESObjectLoadedEvent -> its load check: height from the drawn
	// items, then sitting / swimming / dead handled as usual). So, only when HHS.dll is loaded, we hand that notice to
	// HHS's own listener (found by its code being inside HHS.dll) and to no one else: scripts and other mods see nothing.
	// No settings are changed (an MCM "enable player" that is off stays off: HHS checks it itself). No HHS = nothing.
	namespace
	{
		using LoadedSink = RE::BSTEventSink<RE::TESObjectLoadedEvent>;
		using LoadedSource = RE::BSTEventSource<RE::TESObjectLoadedEvent>;

		// CommonLibF4 keeps the event source's members private; same layout as RE/B/BSTEvent.h
		struct LoadedSourceView
		{
			RE::BSSpinLock             lock;	// 00
			RE::BSTArray<LoadedSink *> sinks;	// 08
		};
		static_assert(offsetof(LoadedSourceView, sinks) == 0x08);

		HMODULE g_hhs = nullptr;
		bool    g_hhsLooked = false;	// main thread only
		bool    g_hhsNoSinkTold = false;

		LoadedSink * HhsSink(LoadedSource *& src)
		{
			if (!g_hhsLooked) {
				g_hhsLooked = true;
				g_hhs = GetModuleHandleW(L"HHS.dll");
				if (g_hhs)
					_MESSAGE("hhs: High Heel System is loaded - it is asked to re-check heels 2 s after a load and 1.5 s after each redraw");
				else
					_MESSAGE("hhs: High Heel System isn't loaded - nothing to do");
			}
			if (!g_hhs)
				return nullptr;
			src = RE::TESObjectLoadedEvent::GetEventSource();
			if (!src)
				return nullptr;
			auto *       view = reinterpret_cast<LoadedSourceView *>(src);
			LoadedSink * found = nullptr;
			view->lock.lock();
			for (LoadedSink * s : view->sinks) {
				if (!s)
					continue;
				HMODULE      m = nullptr;
				const void * vtable = *reinterpret_cast<void * const *>(s);
				if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
						static_cast<LPCWSTR>(vtable), &m) && m == g_hhs) {
					found = s;
					break;
				}
			}
			view->lock.unlock();	// HHS is called below without the game's lock held
			return found;
		}
	}

	void HhsRecheck(RE::Actor * a, const char * why)
	{
		if (!a || !a->Get3D())
			return;
		LoadedSource * src = nullptr;
		LoadedSink *   sink = HhsSink(src);
		if (!sink) {
			if (g_hhs && !g_hhsNoSinkTold) {
				g_hhsNoSinkTold = true;
				_MESSAGE("WARNING: hhs: High Heel System is loaded but its 3D-loaded listener wasn't found - heels aren't re-checked");
			}
			return;
		}
		RE::TESObjectLoadedEvent e{};
		e.formID = a->GetFormID();
		e.loaded = true;
		sink->ProcessEvent(e, src);
		_MESSAGE("hhs: %08X told to re-check heels (%s)", e.formID, why);
	}

	bool InstallCameraFunctions()
	{
		if (!REX::FModule::IsRuntimeOG()) {
			auto checked = [](std::uint64_t id, const std::uint8_t * start, std::size_t n, const char * what) -> std::uintptr_t {
				const std::uintptr_t a = IDAddress(id);
				if (!a || std::memcmp(reinterpret_cast<const void *>(a), start, n) != 0) {
					_MESSAGE("WARNING: %s (ID %llu) doesn't look as expected - not used", what, id);
					return 0;
				}
				return a;
			};
			g_forceThird = reinterpret_cast<CameraFn_t *>(checked(kForceThirdID, kForceThirdStart, sizeof(kForceThirdStart), "ForceThirdPerson"));
			g_forceFirst = reinterpret_cast<CameraFn_t *>(checked(kForceFirstID, kForceFirstStart, sizeof(kForceFirstStart), "ForceFirstPerson"));
			g_armaRace = reinterpret_cast<ArmaRace_t *>(checked(kArmaRaceID, kArmaRaceStartAE, sizeof(kArmaRaceStartAE), "armor addon race test"));
			return g_forceThird && g_forceFirst;
		}
		g_forceThird = CheckedFn<CameraFn_t>(kForceThird, kForceThirdStart, "ForceThirdPerson");
		g_forceFirst = CheckedFn<CameraFn_t>(kForceFirst, kForceFirstStart, "ForceFirstPerson");
		g_armaRace = CheckedFn<ArmaRace_t>(kArmaRace, kArmaRaceStart, "armor addon race test");
		return g_forceThird && g_forceFirst;
	}

	void ForceThirdPerson()
	{
		if (auto * cam = RE::PlayerCamera::GetSingleton(); cam && g_forceThird)
			g_forceThird(cam);
	}

	void ForceFirstPerson()
	{
		if (auto * cam = RE::PlayerCamera::GetSingleton(); cam && g_forceFirst)
			g_forceFirst(cam);
	}

	bool ArmorFitsRace(RE::TESObjectARMO * armo, RE::TESRace * race)
	{
		if (!armo || !race || !g_armaRace)
			return true;
		for (auto & m : armo->modelArray)
			if (m.armorAddon && g_armaRace(m.armorAddon, race))
				return true;
		return false;
	}

	// ------------------------------------------------------------------ item list
	namespace
	{
		std::vector<Item>        g_items;
		std::vector<std::string> g_mods;
	}

	const std::vector<Item> &        Items() { return g_items; }
	const std::vector<std::string> & Mods() { return g_mods; }

	void BuildItemList()
	{
		g_items.clear();
		g_mods.clear();
		auto * dh = RE::TESDataHandler::GetSingleton();
		if (!dh)
			return;
		std::vector<std::string> mods;
		for (RE::TESObjectARMO * a : dh->GetFormArray<RE::TESObjectARMO>()) {
			if (!a || (a->formFlags & 0x4) != 0 || a->modelArray.empty())
				continue;
			const std::uint32_t slots = a->bipedModelData.bipedObjectSlots;
			if (slots == 0 || slots == Slot(60))	// nothing worn / the Pip-Boy
				continue;
			Item it;
			it.armo = a;
			it.name = FormName(a);
			if (Trim(it.name).empty())
				continue;
			it.lname = Lower(it.name);
			it.mod = FileName(a);
			it.slots = slots;
			g_items.push_back(std::move(it));
		}
		std::sort(g_items.begin(), g_items.end(), [](const Item & x, const Item & y) { return x.lname != y.lname ? x.lname < y.lname : x.mod < y.mod; });
		for (auto & it : g_items)
			mods.push_back(it.mod);
		std::sort(mods.begin(), mods.end(), [](const std::string & x, const std::string & y) { return Lower(x) < Lower(y); });
		mods.erase(std::unique(mods.begin(), mods.end()), mods.end());
		g_mods = std::move(mods);
		for (auto & it : g_items)
			it.modIndex = static_cast<int>(std::lower_bound(g_mods.begin(), g_mods.end(), it.mod, [](const std::string & x, const std::string & y) { return Lower(x) < Lower(y); }) - g_mods.begin());
		_MESSAGE("item list: %zu wearable armors from %zu plugins", g_items.size(), g_mods.size());
	}

	// ------------------------------------------------------------------ outfits file
	namespace
	{
		std::vector<Outfit> g_outfits;
		bool                g_outfitsBroken = false;	// the file could not be read: never overwrite it
		std::unordered_set<RE::TESObjectARMO *> g_favItems;
		std::vector<FormKey>                    g_favMissing;	// favourites from plugins not loaded now: kept

		std::filesystem::path OutfitsPath() { return g_dllDir / L"WastelandWardrobe" / L"Outfits.json"; }

		// a path as UTF-8 for the log: path::string() throws when the path has characters the Windows code page
		// can't show (for example Chinese letters on an English Windows)
		std::string PathText(const std::filesystem::path & p)
		{
			const auto u8 = p.u8string();
			return std::string(reinterpret_cast<const char *>(u8.data()), u8.size());
		}

		std::string Hex(std::uint32_t v)
		{
			char b[16];
			std::snprintf(b, sizeof(b), "0x%06X", v);
			return b;
		}

		nlohmann::json KeyJson(const FormKey & k, const std::string & name)
		{
			nlohmann::json j;
			j["plugin"] = k.plugin;
			j["id"] = Hex(k.local);
			if (!name.empty())
				j["name"] = name;
			return j;
		}
	}

	std::vector<Outfit> & Outfits() { return g_outfits; }

	bool IsFavouriteItem(RE::TESObjectARMO * a) { return a && g_favItems.contains(a); }

	void SetFavouriteItem(RE::TESObjectARMO * a, bool on)
	{
		if (!a)
			return;
		if (on)
			g_favItems.insert(a);
		else
			g_favItems.erase(a);
		SaveOutfits();
	}

	// 2.5: the key that hides / shows your holstered weapons (0 = none), kept in Outfits.json
	namespace
	{
		std::atomic<std::uint32_t> g_holsterKey{ 0 };
	}

	std::uint32_t HolsterKey() { return g_holsterKey.load(); }

	void SetHolsterKey(std::uint32_t combo)
	{
		g_holsterKey = combo & 0x7FF;
		PublishOutfitKeys();
	}

	// 2.6: CLOSET MATCH mode (on = a click puts the item on its own slots; off = the slot pop-up asks), kept in Outfits.json
	namespace
	{
		std::atomic<bool> g_closetMatch{ true };
	}

	bool ClosetMatch() { return g_closetMatch.load(); }
	void SetClosetMatch(bool on) { g_closetMatch = on; }

	void LoadOutfits()
	{
		g_outfits.clear();
		g_holsterKey = 0;
		g_closetMatch = true;
		g_favItems.clear();
		g_favMissing.clear();
		g_outfitsBroken = false;
		const auto path = OutfitsPath();
		std::error_code ec;
		if (!std::filesystem::exists(path, ec)) {
			_MESSAGE("outfits: no file yet (%s)", PathText(path).c_str());
			return;
		}
		try {
			std::ifstream in(path, std::ios::binary);
			nlohmann::json j = nlohmann::json::parse(in);
			std::size_t missing = 0;
			for (auto & o : j.at("outfits")) {
				Outfit out;
				out.name = o.value("name", std::string("Outfit"));
				out.favourite = o.value("favourite", false);
				out.full = o.value("kind", std::string("changes")) == "full";
				// "hotkey": combo (key code + 0x100 Ctrl, 0x200 Alt, 0x400 Shift); an early 2.0 test build saved "key": 1-9 = Alt+number
				if (o.contains("hotkey") && o["hotkey"].is_number_integer())
					out.key = static_cast<std::uint32_t>(o["hotkey"].get<std::int64_t>()) & 0x7FF;
				else if (o.contains("key") && o["key"].is_number_integer() && o["key"].get<int>() >= 1 && o["key"].get<int>() <= 9)
					out.key = static_cast<std::uint32_t>('0' + o["key"].get<int>()) | kComboAlt;
				if ((out.key & 0xFF) < 8 || (out.key & 0xFF) == VK_ESCAPE)
					out.key = 0;
				if (out.key)
					for (auto & other : g_outfits)
						if (other.key == out.key)
							other.key = 0;	// one outfit per combo: the later one keeps it
				out.look.hide = 0;
				if (o.contains("hide"))
					for (auto & s : o["hide"]) {
						const int slot = s.get<int>();
						if (slot >= 30 && slot <= 61)
							out.look.hide |= Slot(slot);
					}
				if (o.contains("items"))
					for (auto & it : o["items"]) {
						FormKey k;
						k.plugin = it.value("plugin", std::string());
						k.local = static_cast<std::uint32_t>(std::strtoul(it.value("id", std::string("0")).c_str(), nullptr, 16));
						if (auto * a = ArmorOf(k)) {
							out.look.show.push_back(a);
							// 2.0: the item's styles (plugin + id of each mod); ones from plugins not loaded now are left out
							if (it.contains("styles"))
								for (auto & st : it["styles"]) {
									FormKey sk;
									sk.plugin = st.value("plugin", std::string());
									sk.local = static_cast<std::uint32_t>(std::strtoul(st.value("id", std::string("0")).c_str(), nullptr, 16));
									if (StyleMod * m = AsStyleMod(FormOf(sk)))
										out.look = WithStyle(out.look, a, StylePoint(m), m);
								}
						} else {
							out.missing.push_back(k);
							++missing;
						}
					}
				g_outfits.push_back(std::move(out));
			}
			if (j.contains("favouriteItems"))
				for (auto & it : j["favouriteItems"]) {
					FormKey k;
					k.plugin = it.value("plugin", std::string());
					k.local = static_cast<std::uint32_t>(std::strtoul(it.value("id", std::string("0")).c_str(), nullptr, 16));
					if (auto * a = ArmorOf(k))
						g_favItems.insert(a);
					else
						g_favMissing.push_back(k);
				}
			if (j.contains("closetMatch") && j["closetMatch"].is_boolean())
				g_closetMatch = j["closetMatch"].get<bool>();
			if (j.contains("holsterHotkey") && j["holsterHotkey"].is_number_integer())
				g_holsterKey = static_cast<std::uint32_t>(j["holsterHotkey"].get<std::int64_t>()) & 0x7FF;
			_MESSAGE("outfits: %zu loaded (%zu items from plugins not loaded now), %zu favourite items", g_outfits.size(), missing, g_favItems.size());
			if (const std::uint32_t hk = g_holsterKey.load())
				_MESSAGE("outfits: holstered weapons key %s", KeyComboName(hk).c_str());
			PublishOutfitKeys();
		} catch (const std::exception & ex) {
			g_outfitsBroken = true;
			_MESSAGE("ERROR: outfits file could not be read (%s) - it will not be changed", ex.what());
		}
	}

	namespace
	{
		bool SaveOutfitsImpl();
	}

	// ------------------------------------------------------------------ outfit keys (2.0)
	namespace
	{
		std::mutex                 g_keysLock;
		std::vector<std::uint32_t> g_keys;
	}

	void PublishOutfitKeys()
	{
		std::vector<std::uint32_t> k;
		for (auto & o : g_outfits)
			if (o.key)
				k.push_back(o.key);
		if (const std::uint32_t hk = g_holsterKey.load())
			k.push_back(hk);	// 2.5: read by the same key watch; OutfitHotkey tells them apart
		std::lock_guard lk(g_keysLock);
		g_keys = std::move(k);
	}

	std::vector<std::uint32_t> OutfitKeys()
	{
		std::lock_guard lk(g_keysLock);
		return g_keys;
	}

	std::string KeyComboName(std::uint32_t combo)
	{
		const std::uint32_t vk = combo & 0xFF;
		std::string         s;
		if (combo & kComboCtrl)
			s += "Ctrl+";
		if (combo & kComboAlt)
			s += "Alt+";
		if (combo & kComboShift)
			s += "Shift+";
		if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z'))
			return s + static_cast<char>(vk);
		if (vk >= VK_F1 && vk <= VK_F24)
			return s + "F" + std::to_string(vk - VK_F1 + 1);
		if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9)
			return s + "Num " + std::to_string(vk - VK_NUMPAD0);
		UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
		switch (vk) {	// keys that need the "extended" bit for their name
		case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
		case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: case VK_DIVIDE: case VK_NUMLOCK:
			sc |= 0x100;
			break;
		default:
			break;
		}
		wchar_t name[64] = {};
		if (sc && GetKeyNameTextW(static_cast<LONG>(sc << 16), name, 64) > 0) {
			char utf8[192] = {};
			if (WideCharToMultiByte(CP_UTF8, 0, name, -1, utf8, sizeof(utf8), nullptr, nullptr) > 0)
				return s + utf8;
		}
		char hex[16];
		std::snprintf(hex, sizeof(hex), "key %02X", vk);
		return s + hex;
	}

	// 1.9: never let a save throw out of a click (a bad item name used to crash the game here)
	bool SaveOutfits()
	{
		PublishOutfitKeys();
		try {
			return SaveOutfitsImpl();
		} catch (const std::exception & ex) {
			_MESSAGE("ERROR: outfits: not saved (%s)", ex.what());
		} catch (...) {
			_MESSAGE("ERROR: outfits: not saved (unknown error)");
		}
		return false;
	}

	namespace
	{
	bool SaveOutfitsImpl()
	{
		if (g_outfitsBroken) {
			_MESSAGE("outfits: not saved, the file could not be read when the game started");
			return false;
		}
		nlohmann::json j;
		j["version"] = 4;	// 4 (2.0): items can have "styles"
		j["outfits"] = nlohmann::json::array();
		for (auto & o : g_outfits) {
			nlohmann::json jo;
			jo["name"] = o.name;
			jo["kind"] = o.full ? "full" : "changes";
			if (o.favourite)
				jo["favourite"] = true;
			if (o.key) {
				jo["hotkey"] = o.key;
				jo["hotkeyName"] = KeyComboName(o.key);	// for people reading the file
			}
			jo["hide"] = nlohmann::json::array();
			for (int i = 0; i < 32; ++i)
				if (o.look.hide & (1u << i))
					jo["hide"].push_back(30 + i);
			jo["items"] = nlohmann::json::array();
			for (auto * a : o.look.show) {
				FormKey k;
				if (!KeyOf(a, k))
					continue;
				nlohmann::json ji = KeyJson(k, FormName(a));
				if (const auto * st = o.look.StyleOf(a)) {
					ji["styles"] = nlohmann::json::array();
					for (StyleMod * m : *st) {
						FormKey sk;
						if (KeyOf(m, sk))
							ji["styles"].push_back(KeyJson(sk, StyleName(m)));
					}
				}
				jo["items"].push_back(ji);
			}
			for (auto & k : o.missing)
				jo["items"].push_back(KeyJson(k, ""));
			j["outfits"].push_back(jo);
		}
		j["closetMatch"] = g_closetMatch.load();	// 2.6
		if (const std::uint32_t hk = g_holsterKey.load()) {
			j["holsterHotkey"] = hk;	// 2.5
			j["holsterHotkeyName"] = KeyComboName(hk);
		}
		j["favouriteItems"] = nlohmann::json::array();
		{
			std::vector<std::pair<FormKey, std::string>> favs;
			for (auto * a : g_favItems) {
				FormKey k;
				if (KeyOf(a, k))
					favs.emplace_back(k, FormName(a));
			}
			std::sort(favs.begin(), favs.end(), [](const auto & x, const auto & y) { return x.second < y.second; });
			for (auto & [k, n] : favs)
				j["favouriteItems"].push_back(KeyJson(k, n));
			for (auto & k : g_favMissing)
				j["favouriteItems"].push_back(KeyJson(k, ""));
		}
		const auto path = OutfitsPath();
		std::error_code ec;
		std::filesystem::create_directories(path.parent_path(), ec);
		const auto tmp = path.parent_path() / L"Outfits.json.tmp";
		{
			std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
			if (!out) {
				_MESSAGE("ERROR: outfits: could not write %s", PathText(tmp).c_str());
				return false;
			}
			// item names from some mods aren't valid UTF-8 (old Windows code pages): replace bad bytes instead of throwing
			out << j.dump(1, '\t', false, nlohmann::json::error_handler_t::replace);
			if (!out.good())
				return false;
		}
		if (std::filesystem::exists(path, ec))
			std::filesystem::copy_file(path, path.parent_path() / L"Outfits.json.bak", std::filesystem::copy_options::overwrite_existing, ec);
		if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
			_MESSAGE("ERROR: outfits: could not replace %s (error %lu)", PathText(path).c_str(), GetLastError());
			return false;
		}
		_MESSAGE("outfits: %zu saved", g_outfits.size());
		return true;
	}
	}

	// ------------------------------------------------------------------ co-save (the look in use, per save)
	namespace
	{
		constexpr std::uint32_t FourCC(const char (&c)[5])
		{
			return (static_cast<std::uint32_t>(c[0]) << 24) | (static_cast<std::uint32_t>(c[1]) << 16) | (static_cast<std::uint32_t>(c[2]) << 8) |
			       static_cast<std::uint32_t>(c[3]);
		}
		constexpr std::uint32_t kUID = FourCC("WWRD");
		constexpr std::uint32_t kRecLooks = FourCC("LOOK");
		constexpr std::uint32_t kRecVersion = 3;	// 3 (2.0): styles per item
		constexpr std::uint32_t kRecStage = FourCC("STAG");	// light / held NPC if a save was made while the wardrobe was open
		constexpr std::uint32_t kRecHolster = FourCC("HOLS");	// 2.3: people whose holstered weapons are hidden (u32 count, keys)

		// a saved key back to a ref ID in this load order (0 = plugin not loaded / not a person any more)
		std::uint32_t RefIDOfKey(const std::string & plugin, std::uint32_t local)
		{
			std::uint32_t id = 0;
			if (plugin.empty())
				id = (local == kPlayerID || (local >> 24) == 0xFF) ? local : 0;
			else if (auto * dh = RE::TESDataHandler::GetSingleton()) {
				if (const RE::TESFile * f = dh->LookupLoadedModByName(plugin))
					id = (static_cast<std::uint32_t>(f->GetCompileIndex()) << 24) | (local & 0xFFFFFF);
				else if (const RE::TESFile * lf = dh->LookupLoadedLightModByName(plugin))
					id = 0xFE000000u | (static_cast<std::uint32_t>(lf->GetSmallFileCompileIndex()) << 12) | (local & 0xFFF);
			}
			if (id && id != kPlayerID)
				if (RE::TESForm * f = RE::TESForm::GetFormByID(id); f && f->GetFormType() != RE::ENUM_FORM_ID::kACHR)
					id = 0;
			return id;
		}

		// the plugin + local ID of a reference by its ID alone (works while it is unloaded)
		bool KeyOfID(std::uint32_t id, FormKey & out)
		{
			auto * dh = RE::TESDataHandler::GetSingleton();
			if (!dh)
				return false;
			const RE::TESFile * f = nullptr;
			if ((id >> 24) == 0xFE) {
				f = dh->LookupLoadedLightModByIndex(static_cast<std::uint16_t>((id >> 12) & 0xFFF));
				out.local = id & 0xFFF;
			} else {
				f = dh->LookupLoadedModByIndex(static_cast<std::uint8_t>(id >> 24));
				out.local = id & 0xFFFFFF;
			}
			if (!f)
				return false;
			out.plugin = std::string(f->GetFilename());
			return !out.plugin.empty();
		}

		void WriteString(const F4SE::SerializationInterface * s, const std::string & str)
		{
			const auto n = static_cast<std::uint16_t>(std::min<std::size_t>(str.size(), 0xFFFF));
			s->WriteRecordData(n);
			if (n)
				s->WriteRecordData(str.data(), n);
		}

		bool ReadString(const F4SE::SerializationInterface * s, std::string & out)
		{
			std::uint16_t n = 0;
			if (s->ReadRecordData(n) != sizeof(n))
				return false;
			out.assign(n, '\0');
			return n == 0 || s->ReadRecordData(out.data(), n) == n;
		}

		// record LOOK v3: u32 actor count, then per actor: key (plugin string + u32 local; the player is "" + 0x14,
		// NPCs made at run time are "" + their FF...... ID), u8 enabled, u32 hidden slots, u32 item count, items as
		// plugin string + u32 local ID (v3: then u8 style count and the styles, each plugin string + u32 local ID),
		// then (v2) the NPC's name when dressed.
		void OnSave(const F4SE::SerializationInterface * s)
		{
			struct Saved
			{
				FormKey     key;
				Look        look;
				std::string name;
			};
			std::vector<Saved> all;
			{
				std::lock_guard lk(g_lookLock);
				for (auto & [id, look] : g_looks) {
					if (look.Empty())
						continue;
					FormKey key;
					if (id == kPlayerID || (id >> 24) == 0xFF)
						key.local = id;
					else if (!KeyOfID(id, key))
						continue;
					auto it = g_lookNames.find(id);
					all.push_back({ key, look, it != g_lookNames.end() ? it->second : std::string() });
				}
			}
			std::uint32_t light = 0, held = 0;
			StageRefs(light, held);
			if ((light || held) && s->OpenRecord(kRecStage, 1)) {
				s->WriteRecordData(light);
				s->WriteRecordData(held);
				_MESSAGE("co-save: saved while the wardrobe is open (light %08X, held %08X): cleaned up on load", light, held);
			}
			// 2.3: hidden holstered weapons
			std::vector<FormKey> holsters;
			{
				std::lock_guard lk(g_holsterLock);
				for (std::uint32_t id : g_holsterHide) {
					FormKey key;
					if (id == kPlayerID || (id >> 24) == 0xFF)
						key.local = id;
					else if (!KeyOfID(id, key))
						continue;
					holsters.push_back(key);
				}
			}
			if (!holsters.empty() && s->OpenRecord(kRecHolster, 1)) {
				s->WriteRecordData(static_cast<std::uint32_t>(holsters.size()));
				for (const auto & k : holsters) {
					WriteString(s, k.plugin);
					s->WriteRecordData(k.local);
				}
			}
			if (all.empty() || !s->OpenRecord(kRecLooks, kRecVersion))
				return;
			s->WriteRecordData(static_cast<std::uint32_t>(all.size()));
			for (auto & [key, look, name] : all) {
				WriteString(s, key.plugin);
				s->WriteRecordData(key.local);
				s->WriteRecordData(static_cast<std::uint8_t>(look.enabled ? 1 : 0));
				s->WriteRecordData(look.hide);
				std::vector<std::pair<FormKey, std::vector<FormKey>>> keys;
				for (auto * a : look.show) {
					FormKey k;
					if (!KeyOf(a, k))
						continue;
					std::vector<FormKey> st;
					if (const auto * mods = look.StyleOf(a))
						for (StyleMod * m : *mods) {
							FormKey sk;
							if (KeyOf(m, sk))
								st.push_back(sk);
						}
					keys.emplace_back(k, std::move(st));
				}
				s->WriteRecordData(static_cast<std::uint32_t>(keys.size()));
				for (auto & [k, st] : keys) {
					WriteString(s, k.plugin);
					s->WriteRecordData(k.local);
					s->WriteRecordData(static_cast<std::uint8_t>(std::min<std::size_t>(st.size(), 255)));
					for (std::size_t n = 0; n < st.size() && n < 255; ++n) {
						WriteString(s, st[n].plugin);
						s->WriteRecordData(st[n].local);
					}
				}
				WriteString(s, name);
			}
			_MESSAGE("co-save: %zu look(s) saved", all.size());
		}

		void OnLoad(const F4SE::SerializationInterface * s)
		{
			std::uint32_t type, version, length;
			std::size_t loaded = 0, lost = 0;
			while (s->GetNextRecordInfo(type, version, length)) {
				if (type == kRecStage && version == 1) {
					std::uint32_t light = 0, held = 0;
					if (s->ReadRecordData(light) == sizeof(light) && s->ReadRecordData(held) == sizeof(held))
						SetStageLeftovers(light, held);
					continue;
				}
				if (type == kRecHolster && version == 1) {
					std::uint32_t n = 0;
					if (s->ReadRecordData(n) != sizeof(n))
						break;
					std::size_t got = 0;
					for (std::uint32_t i = 0; i < n; ++i) {
						FormKey key;
						if (!ReadString(s, key.plugin) || s->ReadRecordData(key.local) != sizeof(key.local))
							break;
						if (const std::uint32_t id = RefIDOfKey(key.plugin, key.local)) {
							SetHolsterHidden(id, true);
							++got;
						}
					}
					_MESSAGE("co-save: holstered weapons hidden for %zu person(s)", got);
					continue;
				}
				if (type != kRecLooks || version < 1 || version > kRecVersion) {
					_MESSAGE("co-save: skipped record %08X v%u", type, version);
					continue;
				}
				std::uint32_t actors = 0;
				if (s->ReadRecordData(actors) != sizeof(actors))
					break;
				for (std::uint32_t i = 0; i < actors; ++i) {
					std::string plugin;
					std::uint32_t local = 0, count = 0, hide = 0;
					std::uint8_t enabled = 1;
					if (!ReadString(s, plugin) || s->ReadRecordData(local) != sizeof(local) || s->ReadRecordData(enabled) != sizeof(enabled) ||
						s->ReadRecordData(hide) != sizeof(hide) || s->ReadRecordData(count) != sizeof(count))
						return;
					Look look;
					look.enabled = enabled != 0;
					look.hide = hide;
					std::size_t missing = 0;
					for (std::uint32_t k = 0; k < count; ++k) {
						FormKey key;
						if (!ReadString(s, key.plugin) || s->ReadRecordData(key.local) != sizeof(key.local))
							return;
						std::vector<StyleMod *> mods;
						if (version >= 3) {
							std::uint8_t ns = 0;
							if (s->ReadRecordData(ns) != sizeof(ns))
								return;
							for (std::uint8_t m = 0; m < ns; ++m) {
								FormKey sk;
								if (!ReadString(s, sk.plugin) || s->ReadRecordData(sk.local) != sizeof(sk.local))
									return;
								if (StyleMod * sm = AsStyleMod(FormOf(sk)))
									mods.push_back(sm);
							}
						}
						if (auto * a = ArmorOf(key)) {
							look.show.push_back(a);
							for (StyleMod * sm : mods)
								look = WithStyle(look, a, StylePoint(sm), sm);
						} else
							++missing;
					}
					std::string name;
					if (version >= 2 && !ReadString(s, name))
						return;
					// the NPC may not be in memory now (unloaded cell): the look is kept by ID and shows when they load
					const std::uint32_t id = RefIDOfKey(plugin, local);	// 0: not an NPC any more
					if (!id) {
						++lost;
						continue;
					}
					{
						std::lock_guard lk(g_lookLock);
						g_looks[id] = look;
						if (!name.empty())
							g_lookNames[id] = name;
					}
					++loaded;
					if (missing)
						_MESSAGE("co-save: %08X: %zu item(s) from plugins not loaded now were dropped", id, missing);
				}
			}
			Publish();
			_MESSAGE("co-save: %zu look(s) loaded%s", loaded, lost ? " (some NPCs are gone)" : "");
		}

		void OnRevert(const F4SE::SerializationInterface *)
		{
			ClearAllLooks();
		}
	}

	void RegisterCoSave()
	{
		const auto * s = F4SE::GetSerializationInterface();
		if (!s) {
			_MESSAGE("WARNING: no F4SE serialization interface - looks will not be kept in saves");
			return;
		}
		s->SetUniqueID(kUID);
		s->SetSaveCallback(OnSave);
		s->SetLoadCallback(OnLoad);
		s->SetRevertCallback(OnRevert);
	}
}
