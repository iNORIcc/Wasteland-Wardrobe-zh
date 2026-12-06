// Wasteland Wardrobe - F4SE transmog plugin for Fallout 4 (GPL-3.0-or-later, see LICENSE)
//
// Fallout 4 OG 1.10.163 (fixed addresses), NG 1.10.984 and AE 1.11.x (Address Library IDs).
// Press = in game: a wardrobe menu lists what you wear per body area. Change shows any wearable item from the load
// order in its place, Hide hides it, Reset goes back to the real item. Real gear stays equipped, so stats don't
// change; only what is drawn does. Looks are kept in the save (F4SE co-save); outfits are saved to a file shared by
// all characters. Entry points, F4SE messages and the hotkey are here; see engine.cpp and menu.cpp for the rest.

#include "common.h"

#include <chrono>
#include <thread>

namespace
{
	std::atomic<bool> g_ready{ false };
	std::atomic<bool> g_queued{ false };
	std::atomic<bool> g_outfitQueued{ false };
	std::atomic<bool> g_holsterQueued{ false };
	std::atomic<bool> g_loadCheckQueued{ false };
	std::atomic<bool> g_firePointQueued{ false };

	bool GameIsActiveWindow()
	{
		DWORD pid = 0;
		HWND fg = GetForegroundWindow();
		return fg && GetWindowThreadProcessId(fg, &pid) && pid == GetCurrentProcessId();
	}

	// = (you) and - (the NPC you look at) open the menu; either closes it. Only this thread reads these keys.
	void HotkeyThread()
	{
		bool wasDown[2] = { false, false };
		bool keyWas[256] = {};
		int  looksTick = 0;
		for (;;) {
			// faster while EDIT LOOKS drives the camera, so turning it is smooth
			const bool looksCam = ww::LooksCameraOn();
			// 2.3: also faster for a moment after a redraw while holstered weapons are hidden (the new body's holsters)
			std::this_thread::sleep_for(std::chrono::milliseconds(looksCam || ww::HolsterBusy() ? 8 : 30));
			// 2.3: hidden holstered weapons - a holster mod hangs a new copy each time a weapon is put away
			if (g_ready && ww::HolsterTickWanted() && !g_holsterQueued.exchange(true)) {
				if (const auto * task = F4SE::GetTaskInterface())
					task->AddTask([]() {
						g_holsterQueued = false;
						ww::HolsterTick();
					});
				else
					g_holsterQueued = false;
			}
			// 2.14: after a load, check (once the loading screen is gone) who still needs a redraw
			if (g_ready && ww::LoadCheckWanted() && !g_loadCheckQueued.exchange(true)) {
				if (const auto * task = F4SE::GetTaskInterface())
					task->AddTask([]() {
						g_loadCheckQueued = false;
						ww::LoadCheckTick();
					});
				else
					g_loadCheckQueued = false;
			}
			// 2.15: weapon fire points after a redraw (from the new weapon model)
			if (g_ready && ww::FirePointTickWanted() && !g_firePointQueued.exchange(true)) {
				if (const auto * task = F4SE::GetTaskInterface())
					task->AddTask([]() {
						g_firePointQueued = false;
						ww::FirePointTick();
					});
				else
					g_firePointQueued = false;
			}
			if (looksCam && ww::LooksCameraQueue())
				if (const auto * task = F4SE::GetTaskInterface())
					task->AddTask([]() { ww::LooksCameraTick(); });
			// EDIT LOOKS: about ten times a second, see where LooksMenu is (on the main thread)
			if (ww::LooksPending() && ++looksTick >= (looksCam ? 12 : 3)) {
				looksTick = 0;
				if (const auto * task = F4SE::GetTaskInterface())
					task->AddTask([]() { ww::LooksWatch(); });
			}
			const bool active = GameIsActiveWindow();
			const int keys[2] = { ww::g_set.hotkey, ww::g_set.npcHotkey };
			const bool modifiers = (GetAsyncKeyState(VK_CONTROL) & 0x8000) || (GetAsyncKeyState(VK_MENU) & 0x8000) ||
			                       (GetAsyncKeyState(VK_SHIFT) & 0x8000);
			const auto * cm = RE::ControlMap::GetSingleton();
			const bool typing = cm && cm->byTextEntryCount > 0;	// also while typing in the wardrobe's own boxes
			for (int k = 0; k < 2; ++k) {
				const bool down = active && keys[k] && (GetAsyncKeyState(keys[k]) & 0x8000) != 0;
				// one press = one toggle: opens when closed, closes when open
				if (down && !wasDown[k] && !modifiers && !typing && !ww::KeyCaptureOn() && g_ready && !g_queued.exchange(true)) {
					const bool npc = k == 1;
					if (const auto * task = F4SE::GetTaskInterface())
						task->AddTask([npc]() {
							g_queued = false;
							ww::ToggleMenu(npc);
						});
					else
						g_queued = false;
				}
				wasDown[k] = down;
			}
			// 2.0: outfit keys - each saved combo (key + exactly these modifiers) wears its outfit on you; Alt+0 = look off / on
			const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0, alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0,
					   shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
			const std::uint32_t held = (ctrl ? ww::kComboCtrl : 0) | (alt ? ww::kComboAlt : 0) | (shift ? ww::kComboShift : 0);
			std::vector<std::uint32_t> combos = ww::OutfitKeys();
			combos.push_back(ww::kLookToggleCombo);
			const bool capture = ww::KeyCaptureOn();
			bool now[256] = {};
			for (std::uint32_t c : combos)
				now[c & 0xFF] = active && (GetAsyncKeyState(static_cast<int>(c & 0xFF)) & 0x8000) != 0;
			std::uint32_t pressed = 0;
			for (std::uint32_t c : combos)
				if (!pressed && now[c & 0xFF] && !keyWas[c & 0xFF] && (c & 0x700) == held)
					pressed = c;
			for (std::uint32_t c : combos)
				keyWas[c & 0xFF] = now[c & 0xFF];
			if (pressed && !capture && !typing && g_ready && !g_outfitQueued.exchange(true)) {
				if (const auto * task = F4SE::GetTaskInterface())
					task->AddTask([pressed]() {
						g_outfitQueued = false;
						ww::MainWork mw;
						ww::OutfitHotkey(pressed);
					});
				else
					g_outfitQueued = false;
			}
		}
	}

	void OnF4SEMessage(F4SE::MessagingInterface::Message * msg)
	{
		if (!msg)
			return;
		switch (msg->type) {
		case F4SE::MessagingInterface::kPostLoad:
			// 2.6: hair physics (FSMP) needs the head rebuilt with the body
			for (const char * smp : { "FO4FasterHdtSMP", "hdtSMP", "FO4HdtSMP" })
				if (F4SE::GetPluginInfo(smp)) {
					ww::g_redrawHead = true;
					_MESSAGE("%s is loaded: every redraw rebuilds the head too (keeps hair physics working)", smp);
					break;
				}
			if (F4SE::GetPluginInfo("Fallout4OutfitSystem"))
				_MESSAGE("WARNING: Fallout 4 Outfit System is loaded; both change the same game code");
			break;
		case F4SE::MessagingInterface::kGameDataReady:
			if (msg->data) {
				// 2.0: the game's main thread is the one F4SE tasks run on; plugin load can be another one
				_MESSAGE("threads: plugin load %lu, data ready %lu", ww::g_mainThread.load(), GetCurrentThreadId());
				if (const auto * task = F4SE::GetTaskInterface())
					task->AddTask([]() {
						const DWORD t = GetCurrentThreadId();
						_MESSAGE("threads: F4SE tasks run on %lu%s", t, t == ww::g_mainThread ? " (same)" : " - using it as the main thread");
						ww::g_mainThread = t;
						ww::InstallTypingKeyBlock();	// 2.15
					});
				ww::RegisterMenu();
				ww::BuildItemList();
				ww::LoadOutfits();
				ww::InstallEquipFix();
				g_ready = true;
				_MESSAGE("ready - press = in game for the wardrobe, - for the NPC you look at");
			}
			break;
		case F4SE::MessagingInterface::kPreLoadGame:
			ww::EquipFixHold(120000);
			ww::CloseMenuNow("loading a save");
			ww::ForgetWorld();
			ww::ForgetDrawn();
			break;
		case F4SE::MessagingInterface::kNewGame:
			ww::EquipFixHold(15000);
			ww::CloseMenuNow("new game");
			ww::ForgetWorld();
			ww::ForgetDrawn();
			ww::ClearAllLooks();
			break;
		case F4SE::MessagingInterface::kPostLoadGame:
			ww::EquipFixHold(5000);
			if (const auto * task = F4SE::GetTaskInterface())
				task->AddTask([]() { ww::CleanLeftovers(); });
			ww::PruneLooks("game loaded");
			{
				ww::MainWork mw;	// F4SE messages come from the game's own loop
				ww::Republish();
			}
			ww::RebuildAllLooks();
			_MESSAGE("---- game loaded");
			break;
		default:
			break;
		}
	}

	bool AddressLibraryPresent(std::string & expected)
	{
		const REL::Version game = REX::FModule::GetExecutingModule().GetFileVersion();
		expected = "version-" + game.string("-") + ".bin";

		HMODULE self = nullptr;
		wchar_t dll[MAX_PATH];
		if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCWSTR>(&AddressLibraryPresent), &self) ||
			!self || !GetModuleFileNameW(self, dll, MAX_PATH))
			return false;
		const std::filesystem::path dir = std::filesystem::path(dll).parent_path();
		ww::g_dllDir = dir;
		if (_wcsicmp(dir.parent_path().filename().c_str(), L"F4SE") != 0) {
			expected += " (and this DLL must be in Data\\F4SE\\Plugins)";
			return false;
		}
		std::error_code ec;
		return std::filesystem::exists(dir / expected, ec);
	}

	bool g_queryOk = true;
}

// ---------------------------------------------------------------------- plugin entry points
F4SE_PLUGIN_VERSION = []() noexcept {
	F4SE::PluginVersionData v{};
	v.PluginVersion({ WW_VER_MAJOR, WW_VER_MINOR, 0, 0 });
	v.PluginName("WastelandWardrobe");
	v.AuthorName("JohnDongSilvers");
	v.UsesAddressLibraryNG(true);
	v.UsesAddressLibraryAE(true);
	v.IsLayoutDependentNG(true);
	v.IsLayoutDependentAE(true);
	v.CompatibleVersions({ F4SE::RUNTIME_LATEST });
	return v;
}();

F4SE_PLUGIN_QUERY(const F4SE::QueryInterface * a_f4se, F4SE::PluginInfo * a_info)
{
	a_info->infoVersion = F4SE::PluginInfo::kVersion;
	a_info->name = "WastelandWardrobe";
	a_info->version = WW_VERSION_INT;
	g_queryOk = !a_f4se->IsEditor() && a_f4se->F4SEVersion() >= REL::Version{ 0, 6, 22, 0 };
	return g_queryOk;
}

F4SE_PLUGIN_LOAD(const F4SE::LoadInterface * a_f4se)
{
	if (!g_queryOk || a_f4se->IsEditor())
		return false;

	F4SE::InitInfo info{};
	info.log = true;
	info.logName = "WastelandWardrobe";
	info.logPattern = "%v";
	info.trampoline = true;
	info.trampolineSize = 512;
	info.hook = false;
	F4SE::Init(a_f4se, info);
	ww::g_mainThread = GetCurrentThreadId();

	const REL::Version f4se = F4SE::GetF4SEVersion();
	const REL::Version game = REX::FModule::GetExecutingModule().GetFileVersion();
	_MESSAGE("Wasteland Wardrobe %s", WW_VERSION);
	_MESSAGE("Fallout 4 %s, F4SE %s", game.string().c_str(), f4se.string().c_str());
	// OG: 1.10.163 only (fixed addresses). NG (1.10.984) / AE (1.11.x): Address Library IDs, call sites found at
	// run time and checked; anything unexpected switches the wardrobe off (see the log)
	if (REX::FModule::IsRuntimeOG() && game != REL::Version{ 1, 10, 163, 0 }) {
		_MESSAGE("this build knows Fallout 4 OG 1.10.163, NG 1.10.984 and AE 1.11.x - staying off");
		return true;
	}
	_MESSAGE("runtime: %s", REX::FModule::IsRuntimeOG() ? "OG" : REX::FModule::IsRuntimeNG() ? "NG" : "AE");

	std::string expected;
	if (!AddressLibraryPresent(expected)) {
		_MESSAGE("ERROR: Address Library file %s not found next to this DLL - switched off", expected.c_str());
		return false;
	}

	ww::LoadSettings();
	_MESSAGE("settings: Hotkey=0x%02X LogCalls=%d Camera=%d HideHUD=%d RebuildDelayMs=%d HoverPreviewMs=%d FontSize=%d CameraFOV=%.0f",
		ww::g_set.hotkey, ww::g_set.logCalls, ww::g_set.camera, ww::g_set.hideHUD, ww::g_set.rebuildDelayMs, ww::g_set.hoverDelayMs, ww::g_set.fontSize,
		ww::g_set.cameraFOV);

	const auto * messaging = F4SE::GetMessagingInterface();
	if (!messaging || !F4SE::GetTaskInterface()) {
		_MESSAGE("missing F4SE interfaces (messaging / task)");
		return false;
	}
	if (!ww::InstallHooks())
		return true;
	if (!ww::InstallCameraFunctions())
		_MESSAGE("WARNING: camera functions not found - the menu won't switch from first person");
	ww::RegisterCoSave();
	messaging->RegisterListener(OnF4SEMessage);
	std::thread(HotkeyThread).detach();
	_MESSAGE("loaded");
	return true;
}
