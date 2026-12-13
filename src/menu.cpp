// Wasteland Wardrobe - the wardrobe menu (= on you, - on the NPC you look at): rows, picker, outfits, the stage
// camera, the light and the freeze (GPL-3.0-or-later, see LICENSE)
//
// The menu is its own registered game menu. Its movie (Interface\WastelandWardrobe.swf) is an empty AS3 movie; every
// control is made from here with Scaleform calls (MovieClip, TextField), like LooksMenu Search and SPECIAL Perk Chart.
// Scaleform is only touched from the menu's own calls (constructor, ProcessMessage, AdvanceMovie and the movie's event
// handlers). Game changes (camera mode, rebuilds, the light, NPC pause) go through the F4SE task queue.
// The game is not paused: the character keeps its idle pose, the camera is the game's free camera turned to face them.

#include "gfx.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <functional>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace ww
{
	using namespace gfx;

	namespace
	{
		// ------------------------------------------------------------------ layout (movie is 1280 x 720)
		constexpr double kW = 1280, kH = 720;
		constexpr double kPX = 24, kPY = 24, kPW = 540, kPH = 672;	// the panel
		constexpr double kIW = kPW - 32;	// inside the panel
		constexpr double kContentY = 112;
		constexpr int    kRowPool = 14;	// wearing rows (2.6: one line each, was 9 x 56)
		constexpr double kRowH = 36;
		constexpr int    kResPool = 15;	// picker results
		constexpr double kResY = 204, kResH = 26;
		constexpr double kResW = kPW - 24 - 20;	// room for the scroll bar
		constexpr int    kOutPool = 13;	// outfit rows
		constexpr double kOutY = 150, kOutH = 36;
		constexpr int    kModPool = 12;	// plugin dropdown lines
		constexpr int    kWhoPool = 16;	// WHO dropdown lines
		constexpr int    kStylePool = 12;	// 2.0: STYLE dropdown lines
		constexpr int    kSlotPool = 16;	// 2.5: CLOSET slot pop-up lines (Chinese build: one line per slot the item covers)
		constexpr double kSlotH = 22;
		constexpr double kStyleX = 140, kStyleW = kPW - 16 - 140;
		constexpr double kBtnH = 24;
		constexpr double kStatusY = kPH - 50;

		constexpr std::uint32_t kWhite = 0xFFFFFF, kText = 0xDADADA, kDim = 0x9A9A9A, kFaint = 0x6A6A6A, kAccent = 0xFFC864;
		constexpr std::uint32_t kAmber = 0xFFB030, kRed = 0xFF5A4A;

		constexpr std::uint32_t kLightForm = 0x0517B0;	// Fallout4.esm DefaultLightWhite01NS (omni, no shadow, no model)
		constexpr std::uint32_t kCompanionFaction = 0x023C01;	// Fallout4.esm CurrentCompanionFaction
		constexpr float         kNearby = 2100.0F;	// about 30 m

		// ------------------------------------------------------------------ row model
		struct Row
		{
			std::string         group;
			std::uint32_t       mask = 0;
			RE::TESObjectARMO * real = nullptr;	// worn real item (or none)
			RE::TESObjectARMO * shown = nullptr;	// look item drawn there (or none)
			bool                hidden = false;
			bool                weapons = false;	// 2.3: the HOLSTERED WEAPONS row (eye only; hidden = holster copies hidden)
			int                 area = 0;	// 2.7: kGroups index of the row's body area
			bool                extra = false;	// 2.7: the drawn item belongs to another area mainly (an outfit's arm row)
		};

		struct Group
		{
			const char *  name;
			std::uint32_t slots;
			bool          emptyRow;	// listed even when nothing is worn there
		};
		const Group kGroups[] = {
			{ "槽位30", Slot(30), false },
			{ "槽位31", Slot(31), false },
			{ "槽位32", Slot(32), false },
			{ "槽位33", Slot(33), false },
			{ "槽位34", Slot(34), false },
			{ "槽位35", Slot(35), false },
			{ "槽位36", Slot(36), false },
			{ "槽位37", Slot(37), false },
			{ "槽位38", Slot(38), false },
			{ "槽位39", Slot(39), false },
			{ "槽位40", Slot(40), false },
			{ "槽位41", Slot(41), false },
			{ "槽位42", Slot(42), false },
			{ "槽位43", Slot(43), false },
			{ "槽位44", Slot(44), false },
			{ "槽位45", Slot(45), false },
			{ "槽位46", Slot(46), false },
			{ "槽位47", Slot(47), false },
			{ "槽位48", Slot(48), false },
			{ "槽位49", Slot(49), false },
			{ "槽位50", Slot(50), false },
			{ "槽位51", Slot(51), false },
			{ "槽位52", Slot(52), false },
			{ "槽位53", Slot(53), false },
			{ "槽位54", Slot(54), false },
			{ "槽位55", Slot(55), false },
			{ "槽位56", Slot(56), false },
			{ "槽位57", Slot(57), false },
			{ "槽位58", Slot(58), false },
			{ "槽位59", Slot(59), false },
			{ "槽位60", Slot(60), false },
			{ "槽位61", Slot(61), false },
			{ "其他", 0xFFFFFFFFu, false },	// (every slot has its own row now; nothing falls in here)
		};
		constexpr int kOtherGroup = static_cast<int>(std::size(kGroups)) - 1;

		// the body area an item or row belongs to: the first area (top to bottom) it covers
		int GroupOf(std::uint32_t mask)
		{
			for (int i = 0; i < kOtherGroup; ++i)
				if (mask & kGroups[i].slots)
					return i;
			return kOtherGroup;
		}

		std::string AreaList(std::uint32_t mask)
		{
			return mask ? "槽位 " + SlotList(mask) : std::string();
		}

		// 2.7: one row per body area, always (user: arm / leg rows were missing). Rows used to be made per real item, so one
		// real item over several areas (an outfit with arms and legs) was a single row. An item over several areas now
		// shows on each of them; the row's mask also holds that item's slots, so the eye / CHANGE / reset act on the whole
		// item (as before). OTHER (slots no area has) only when something is there. HOLSTERED WEAPONS stays last.
		std::vector<Row> BuildRows(RE::Actor * actor, const Look & look)
		{
			std::vector<Row> rows;
			const auto worn = WornArmor(actor);
			std::uint32_t named = 0;
			for (int g = 0; g < kOtherGroup; ++g)
				named |= kGroups[g].slots;
			for (int g = 0; g <= kOtherGroup; ++g) {
				const std::uint32_t gs = g == kOtherGroup ? ~named : kGroups[g].slots;
				Row r;
				r.area = g;
				r.group = kGroups[g].name;
				for (auto * a : look.show)
					if (a->bipedModelData.bipedObjectSlots & gs) {
						r.shown = a;
						break;
					}
				for (auto * a : worn)
					if (a->bipedModelData.bipedObjectSlots & gs) {
						r.real = a;
						break;
					}
				r.hidden = !r.shown && (look.hide & gs) != 0;
				if (g == kOtherGroup && !r.shown && !r.real && !r.hidden)
					break;	// nothing in the odd slots
				RE::TESObjectARMO * drawn = r.shown ? r.shown : r.real;
				const std::uint32_t ds = drawn ? drawn->bipedModelData.bipedObjectSlots : 0;
				r.mask = (g == kOtherGroup ? (look.hide & gs) : gs) | ds;
				r.extra = drawn && g != kOtherGroup && GroupOf(drawn->bipedModelData.bipedObjectSlots) != g;
				rows.push_back(r);
			}
			// 2.3: last row, put-away weapons (a holster mod draws them; the weapon in your hands always shows)
			if (actor) {
				Row w;
				w.weapons = true;
				w.group = "收起的武器";
				w.hidden = HolsterHidden(actor->GetFormID());
				rows.push_back(w);
			}
			return rows;
		}

		// what a change on a row does to the look
		Look WithItem(Look l, std::uint32_t rowMask, RE::TESObjectARMO * item)
		{
			const std::uint32_t m = rowMask | item->bipedModelData.bipedObjectSlots;
			std::erase_if(l.show, [m](RE::TESObjectARMO * s) { return (s->bipedModelData.bipedObjectSlots & m) != 0; });
			l.hide &= ~m;
			l.show.push_back(item);
			l.enabled = true;
			return l;
		}

		Look WithHidden(Look l, std::uint32_t rowMask)
		{
			std::erase_if(l.show, [rowMask](RE::TESObjectARMO * s) { return (s->bipedModelData.bipedObjectSlots & rowMask) != 0; });
			l.hide |= rowMask;
			l.enabled = true;
			return l;
		}

		Look WithReset(Look l, std::uint32_t rowMask)
		{
			for (auto * s : l.show)
				if (s->bipedModelData.bipedObjectSlots & rowMask)
					l.styles.erase(s);	// 2.0: RESET forgets the style too
			std::erase_if(l.show, [rowMask](RE::TESObjectARMO * s) { return (s->bipedModelData.bipedObjectSlots & rowMask) != 0; });
			l.hide &= ~rowMask;
			return l;
		}

		// everything that is drawn on the actor now (real gear that isn't hidden or covered + shown items)
		std::vector<RE::TESObjectARMO *> VisibleItems(RE::Actor * actor, const Look & look)
		{
			std::vector<RE::TESObjectARMO *> out;
			const std::uint32_t skip = look.enabled ? (look.hide | look.ShowMask()) : 0;
			for (auto * a : WornArmor(actor))
				if (!(a->bipedModelData.bipedObjectSlots & skip))
					out.push_back(a);
			if (look.enabled)
				for (auto * s : look.show)
					out.push_back(s);
			return out;
		}

		// 2.9: a key name short enough for a CHANGE-sized button ("Ctrl+Alt+H" -> "C+A+H")
		std::string ShortKey(std::string s)
		{
			for (auto [from, to] : { std::pair{ "Ctrl+", "C+" }, std::pair{ "Alt+", "A+" }, std::pair{ "Shift+", "S+" } })
				if (auto p = s.find(from); p != std::string::npos)
					s.replace(p, std::strlen(from), to);
			return s.size() <= 7 ? s : s.substr(0, 7);
		}

		std::string Cut(std::string s, std::size_t n)
		{
			if (s.size() <= n)
				return s;
			s.resize(n);
			while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80)	// don't cut a UTF-8 letter in half
				s.pop_back();
			if (!s.empty())
				s.pop_back();
			return s + "...";
		}

		bool KeyDown(int vk) { return vk && (GetAsyncKeyState(vk) & 0x8000) != 0; }

		bool GameIsActiveWindow()
		{
			DWORD pid = 0;
			HWND fg = GetForegroundWindow();
			return fg && GetWindowThreadProcessId(fg, &pid) && pid == GetCurrentProcessId();
		}

		void RunTask(std::function<void()> fn)
		{
			if (const auto * t = F4SE::GetTaskInterface())
				t->AddTask(std::move(fn));
		}

		enum class LightMode
		{
			kOff,
			kCamera,
			kTop,
			kSide,
			kCount
		};
		const char * const kLightNames[] = { "灯光：关", "灯光：相机", "灯光：顶部", "灯光：侧面" };

		// where the light goes: CAMERA (between the camera and them), TOP (above), SIDE (front-left key light)
		RE::NiPoint3 LightSpot(LightMode m, const RE::NiPoint3 & p, float yaw, float height, const RE::NiPoint3 * camPos)
		{
			const float sy = std::sin(yaw), cy = std::cos(yaw);	// toward the camera side
			switch (m) {
			case LightMode::kCamera:
				if (camPos) {
					const RE::NiPoint3 mid{ p.x, p.y, p.z + height };
					return { mid.x + (camPos->x - mid.x) * 0.35F, mid.y + (camPos->y - mid.y) * 0.35F, mid.z + (camPos->z - mid.z) * 0.35F + 25.0F };
				}
				return { p.x + sy * 90.0F, p.y + cy * 90.0F, p.z + 110.0F };
			case LightMode::kTop:
				return { p.x + sy * 25.0F, p.y + cy * 25.0F, p.z + 200.0F };
			default:	// side: 55 degrees to the left of the camera direction
			{
				const float a = yaw + 0.96F;
				return { p.x + std::sin(a) * 120.0F, p.y + std::cos(a) * 120.0F, p.z + 135.0F };
			}
			}
		}

		// ------------------------------------------------------------------ who can be dressed
		bool IsCompanion(RE::Actor * a)
		{
			static RE::TESFaction * fac = nullptr;
			if (!fac)
				if (auto * dh = RE::TESDataHandler::GetSingleton())
					if (RE::TESForm * f = dh->LookupForm(kCompanionFaction, "Fallout4.esm"); f && f->GetFormType() == RE::ENUM_FORM_ID::kFACT)
						fac = static_cast<RE::TESFaction *>(f);
			return fac && a && a->IsInFaction(fac);
		}

		bool PlayableRace(RE::Actor * a) { return a && a->race && (a->race->data.flags & 0x1) != 0; }

		// why this actor can't be dressed now (nullptr = can)
		const char * CantDress(RE::Actor * a)
		{
			auto * p = RE::PlayerCharacter::GetSingleton();
			if (!a || !p)
				return "不在场";
			if (a == p)
				return nullptr;
			if (!a->Get3D())
				return "不在附近";
			if (a->IsDead(false))
				return "已死亡";
			if (a->IsInCombat() || a->GetHostileToActor(p))
				return "处于敌对或战斗状态";
			if (ActorInPowerArmor(a))
				return "正穿着动力装甲";
			if (!PlayableRace(a))
				return "无法穿衣服";
			return nullptr;
		}

		float Dist(RE::TESObjectREFR * a, RE::TESObjectREFR * b)
		{
			const RE::NiPoint3 x = a->GetPosition(), y = b->GetPosition();
			return std::sqrt((x.x - y.x) * (x.x - y.x) + (x.y - y.y) * (x.y - y.y) + (x.z - y.z) * (x.z - y.z));
		}

		std::vector<RE::Actor *> LoadedActors()
		{
			std::vector<RE::Actor *> out;
			auto * pl = RE::ProcessLists::GetSingleton();
			if (!pl)
				return out;
			for (auto & h : pl->highActorHandles) {
				auto a = h.get();
				if (a && a.get() != RE::PlayerCharacter::GetSingleton())
					out.push_back(a.get());
			}
			return out;
		}

		// the NPC under the crosshair: the actor nearest to the view line, up to about 20 m away
		RE::Actor * PickNPC()
		{
			auto * p = RE::PlayerCharacter::GetSingleton();
			if (!p)
				return nullptr;
			RE::NiPoint3 o, d;
			p->GetEyeVector(o, d, true);
			const float dl = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
			if (dl < 0.001F)
				return nullptr;
			d.x /= dl;
			d.y /= dl;
			d.z /= dl;
			RE::Actor * best = nullptr;
			float bestScore = 1e9F;
			for (RE::Actor * a : LoadedActors()) {
				if (!a->Get3D() || a->IsDead(false))
					continue;
				const RE::NiPoint3 pos = a->GetPosition();
				for (float h : { 60.0F, 100.0F, 20.0F }) {	// chest, head, legs
					const float vx = pos.x - o.x, vy = pos.y - o.y, vz = pos.z + h - o.z;
					const float t = vx * d.x + vy * d.y + vz * d.z;
					if (t < 10.0F || t > 1500.0F)
						continue;
					const float px = vx - t * d.x, py = vy - t * d.y, pz = vz - t * d.z;
					const float perp = std::sqrt(px * px + py * py + pz * pz);
					if (perp > 35.0F + t * 0.05F)
						continue;
					const float score = perp / t;
					if (score < bestScore) {
						bestScore = score;
						best = a;
					}
				}
			}
			return best;
		}

		std::atomic<std::uint32_t> g_openTarget{ kPlayerID };

		// ------------------------------------------------------------------ the light (a vanilla light placed in front of the actor)
		std::atomic<std::uint32_t> g_lightRef{ 0 };
		std::atomic<std::uint32_t> g_heldNPC{ 0 };	// NPC we held still (SetRestrained 1); released when we're done with them
		std::uint32_t              g_leftLight = 0, g_leftHeld = 0;	// from a save made while the wardrobe was open

		RE::TESForm * LightBase()
		{
			auto * dh = RE::TESDataHandler::GetSingleton();
			return dh ? dh->LookupForm(kLightForm, "Fallout4.esm") : nullptr;
		}

		// only ever delete a light we placed: a run-time reference of the vanilla light
		RE::TESObjectREFR * OurLight(std::uint32_t id)
		{
			RE::TESForm * f = id && (id >> 24) == 0xFF ? RE::TESForm::GetFormByID(id) : nullptr;
			RE::TESForm * base = LightBase();
			if (!f || !base || f->GetFormType() != RE::ENUM_FORM_ID::kREFR)
				return nullptr;
			auto * r = static_cast<RE::TESObjectREFR *>(f);
			return r->GetObjectReference() == base ? r : nullptr;
		}

		void LightPlace(std::uint32_t actorID)
		{
			RE::Actor * a = ActorByID(actorID);
			RE::TESForm * base = LightBase();
			RE::TESObjectCELL * cell = a ? a->GetParentCell() : nullptr;
			if (!a || !base || !cell || g_lightRef)
				return;
			auto lights = [&]() {
				std::vector<std::uint32_t> ids;
				cell->ForEachReference([&](RE::TESObjectREFR * r) {
					if (r->GetObjectReference() == base && (r->GetFormID() >> 24) == 0xFF)
						ids.push_back(r->GetFormID());
					return RE::BSContainer::ForEachResult::kContinue;
				});
				return ids;
			};
			const std::vector<std::uint32_t> before = lights();	// someone else's lights of the same kind are left alone
			char cmd[64];
			std::snprintf(cmd, sizeof(cmd), "placeatme %X 1", base->GetFormID());
			if (!RunConsole(cmd, a))
				return;
			std::uint32_t found = 0;
			for (std::uint32_t id : lights())
				if (std::find(before.begin(), before.end(), id) == before.end() && id > found)
					found = id;
			g_lightRef = found;
			_MESSAGE("light: %s", found ? "placed" : "NOT found after placing - no light");
		}

		void RemoveLight(std::uint32_t id)
		{
			if (RE::TESObjectREFR * r = OurLight(id)) {
				RunConsole("disable", r);
				RunConsole("markfordelete", r);
				_MESSAGE("light: removed");
			}
		}

		void LightRemove() { RemoveLight(g_lightRef.exchange(0)); }

		void SetRestrainedLater(std::uint32_t id, bool on)
		{
			RunTask([id, on]() {
				if (RE::Actor * x = ActorByID(id))
					RunConsole(on ? "SetRestrained 1" : "SetRestrained 0", x);
			});
		}

		// lets the held NPC go (taken at once, the command runs on the next task)
		void ReleaseHeld()
		{
			if (const std::uint32_t id = g_heldNPC.exchange(0))
				SetRestrainedLater(id, false);
		}

		RE::NiLight * FindLight(RE::NiAVObject * o, int depth)
		{
			if (!o || depth > 3)
				return nullptr;
			if (RE::NiLight * l = o->IsLight())
				return l;
			if (RE::NiNode * n = o->IsNode())
				for (auto & c : n->children)
					if (RE::NiLight * l = FindLight(c.get(), depth + 1))
						return l;
			return nullptr;
		}

		void LightMove(RE::NiPoint3 to)
		{
			RE::TESObjectREFR * r = OurLight(g_lightRef.load());
			RE::NiAVObject * node = r ? r->Get3D() : nullptr;
			if (!node)
				return;
			if (RE::NiLight * l = FindLight(node, 0)) {
				l->SetRadius(g_set.lightRadius);
				l->dimmer = g_set.lightBrightness;
			}
			const RE::NiPoint3 w = node->world.translate;
			node->local.translate.x += to.x - w.x;
			node->local.translate.y += to.y - w.y;
			node->local.translate.z += to.z - w.z;
			RE::NiUpdateData ud;
			node->Update(ud);
		}

		// ------------------------------------------------------------------ EDIT LOOKS: LooksMenu on the same character
		// 0 = nothing, 1 = wardrobe closing (LooksMenu not asked yet), 2 = asked, waiting for it, 3 = LooksMenu open,
		// 4 = LooksMenu closed, wardrobe again. Run on the main thread (tasks queued by the hotkey thread).
		std::atomic<int>    g_looksStage{ 0 };
		std::atomic<ULONGLONG> g_looksReopenAt{ 0 };	// 1.9: wardrobe asked to open again after LooksMenu (0 = not waiting)
		std::uint32_t       g_looksTarget = 0;
		ULONGLONG           g_looksSince = 0;
		RE::ObjectRefHandle g_prevPick;
		bool                g_pickSet = false;

		bool LooksMenuInstalled() { return GetModuleHandleW(L"f4ee.dll") != nullptr; }
		bool OrbitCameraInstalled() { return GetModuleHandleW(L"LooksMenuOrbitCamera.dll") != nullptr; }

		// the wardrobe's free camera, kept on while LooksMenu is open (handed over by the closing wardrobe and taken
		// back by the reopened one). Main thread, except the hand-over at close.
		struct LooksCam
		{
			bool  active = false;
			bool  leaveFree = false;	// we entered free camera: leave it when done
			bool  backToFirst = false;	// you were in first person
			float fov = 0;
			float yaw = 0, dist = 210, height = 70;
			// 1.6: FREEZE and LIGHT carry on in LooksMenu (buttons top left of LooksMenu)
			LightMode    light = LightMode::kOff;
			bool         freeze = false;
			bool         frozen = false;	// time stopped right now
			ULONGLONG    lastInput = 0;	// FREEZE: time runs while you click / type, stops a moment after
			RE::NiPoint3 lightAt{};
			ULONGLONG    lightSent = 0;
		};
		LooksCam          g_looksCam;
		std::atomic<int>  g_looksWheel{ 0 };	// wheel clicks seen by the mouse hook, used by the camera tick
		std::atomic<int>  g_looksAsk{ 0 };	// LooksMenu bar: 1 = FREEZE clicked, 2 = LIGHT clicked
		std::atomic<int>  g_looksShown{ -1 };	// what the bar shows: freeze * 16 + light (-1 = nothing yet)
		std::atomic<bool> g_looksBar{ false };	// our bar is in LooksMenu

		RE::FreeCameraState * FreeState(RE::PlayerCamera * c)
		{
			if (!c || !c->QCameraEquals(RE::CameraStates::kFree))
				return nullptr;
			auto st = c->GetCameraCurrentState();
			return st ? static_cast<RE::FreeCameraState *>(st.get()) : nullptr;	// owned by the camera
		}

		// FREEZE = the free camera with time stopped (tfc 1); off and on again switches it.
		// 2.0: switching the free camera off puts the view back behind the player, and the free camera starts again
		// from there, so for one frame that spot was drawn (the "camera flash" just after every redraw with FREEZE on).
		// The view is put back at once now, in the same step: the free camera's position and the camera node.
		void SetTimeFrozen(bool frozen)
		{
			auto * c = RE::PlayerCamera::GetSingleton();
			RE::FreeCameraState * was = FreeState(c);
			if (!was)
				return;
			const RE::NiPoint3          pos = was->translation;
			const RE::BSTPoint2<float>  rot = was->rotation;
			const bool                  haveRoot = c->cameraRoot.get() != nullptr;
			const RE::NiTransform       local = haveRoot ? c->cameraRoot->local : RE::NiTransform{};
			c->ToggleFreeCameraMode(false);
			c->ToggleFreeCameraMode(frozen);
			if (RE::FreeCameraState * fs = FreeState(c)) {
				fs->translation = pos;
				fs->rotation = rot;
			}
			if (haveRoot && c->cameraRoot.get()) {
				c->cameraRoot->local = local;
				RE::NiUpdateData ud;
				c->cameraRoot->Update(ud);
			}
		}
		std::atomic<bool> g_looksCamQueued{ false };
		bool              g_looksDrag = false;
		POINT             g_looksCursor{};

		void RestoreLooksCam()
		{
			if (!g_looksCam.active)
				return;
			const LooksCam lc = g_looksCam;
			g_looksCam.active = false;
			if (lc.light != LightMode::kOff)
				RemoveLight(g_lightRef.exchange(0));
			auto * c = RE::PlayerCamera::GetSingleton();
			if (!c)
				return;
			if (lc.frozen && !lc.leaveFree)
				SetTimeFrozen(false);	// you were in free camera before: stays on, time runs
			if (lc.leaveFree && c->QCameraEquals(RE::CameraStates::kFree))
				c->ToggleFreeCameraMode(false);
			if (lc.fov > 1.0F)
				c->worldFOV = lc.fov;
			if (lc.backToFirst)
				ForceFirstPerson();
			_MESSAGE("looks: camera given back");
		}

		void BeginLooks(std::uint32_t id)
		{
			g_looksTarget = id;
			g_looksSince = GetTickCount64();
			g_looksReopenAt = 0;
			g_looksStage = 1;
		}

		// release = also let a held NPC go (no wardrobe will take them over)
		void EndLooks(bool release)
		{
			if (!g_looksStage.exchange(0))
				return;
			if (g_pickSet)
				RE::Console::GetPickRef() = g_prevPick;	// the console's selection as it was
			g_pickSet = false;
			g_prevPick = {};
			g_looksTarget = 0;
			g_looksBar = false;
			if (release) {
				ReleaseHeld();
				RestoreLooksCam();
			}
		}

		// the main-thread half of the EDIT LOOKS watch
		void WatchLooks();
		bool OpenOn(std::uint32_t target, bool quiet);	// open the wardrobe (checks done by the caller or quiet)

		// ------------------------------------------------------------------ the menu
		class WardrobeMenu;
		WardrobeMenu *    g_menu = nullptr;
		std::atomic<bool> g_open{ false };
		std::atomic<bool> g_typingInBox{ false };	// 2.15: a Wardrobe text box has focus
		std::atomic<bool> g_keyCapture{ false };	// 2.0: KEY clicked - the menu waits for a key press (the hotkey thread leaves keys alone)
		std::atomic<bool> g_opening{ false };
		std::atomic<ULONGLONG> g_openingAt{ 0 };
		std::atomic<ULONGLONG> g_closedAt{ 0 };
		std::atomic<const char *> g_closeAsk{ nullptr };	// close asked from outside the menu: done in the menu's own update

		enum class View
		{
			kRows,
			kPicker,
			kOutfits
		};

		enum class Cam
		{
			kOff,
			kWaitThird,	// asked for third person, waiting for it
			kWaitFree,	// asked for the free camera, waiting for it
			kOn,
			kFailed
		};

		const char * const kLightItems[] = { "关闭", "相机（来自相机方向）", "顶部（从上方）", "侧面（左前方）" };

		std::string PlayerName()
		{
			auto * p = RE::PlayerCharacter::GetSingleton();
			if (!p)
				return "你";
			const char * n = p->GetDisplayFullName();
			std::string s = n ? Trim(n) : "";
			if (s.empty())
				s = Trim(FormName(p->GetNPC()));
			return s.empty() ? "你" : s;
		}

		std::string WhoName(std::uint32_t id) { return id == kPlayerID ? PlayerName() : ActorName(ActorByID(id)); }

		struct WhoLine
		{
			std::string   text;
			std::uint32_t id = 0;	// 0 = header
			bool          enabled = true;
		};

		// 2.0: a line of the STYLE dropdown: a heading (mod slot), "Default", or a style
		struct StyleLine
		{
			std::string   text, note;
			bool          header = false;
			int           group = -1;	// index into StylesOf(item)
			StyleMod *    mod = nullptr;	// nullptr on a non-header line = the item's default there
		};

		class WardrobeMenu : public RE::IMenu
		{
		public:
			static RE::IMenu * Create(const RE::UIMessage &) { return new WardrobeMenu(); }

			WardrobeMenu()
			{
				g_menu = this;
				m_target = g_openTarget.load();
				menuFlags.set(RE::UI_MENU_FLAGS::kUsesCursor, RE::UI_MENU_FLAGS::kDisablePauseMenu, RE::UI_MENU_FLAGS::kUpdateUsesCursor,
					RE::UI_MENU_FLAGS::kRequiresUpdate, RE::UI_MENU_FLAGS::kUsesMenuContext);
				depthPriority = RE::UI_DEPTH_PRIORITY::kStandard;
				auto * sm = RE::BSScaleformManager::GetSingleton();
				const bool ok = sm && sm->LoadMovieEx(*this, "Interface/WastelandWardrobe.swf", "", RE::BSScaleformManager::ScaleModeType::kShowAll, 0.0F);
				_MESSAGE("menu: created, movie %s", ok && uiMovie ? "loaded" : "NOT loaded (Interface\\WastelandWardrobe.swf missing?)");
				if (ok && uiMovie)
					Build();
			}

			~WardrobeMenu() override
			{
				g_keyCapture = false;
				EndStage("menu destroyed");
				if (g_menu == this)
					g_menu = nullptr;
				g_open = false;
				g_typingInBox = false;	// 2.15
				FlushRebuild(true);	// 2.2: a redraw that waited for the menu (e.g. a preview undone on close)
			}

			RE::UI_MESSAGE_RESULTS ProcessMessage(RE::UIMessage & a_message) override
			{
				switch (*a_message.type) {
				case RE::UI_MESSAGE_TYPE::kShow:
					g_open = true;
					g_opening = false;
					if (m_built)
						BeginStage();
					return RE::UI_MESSAGE_RESULTS::kHandled;
				case RE::UI_MESSAGE_TYPE::kHide:
				case RE::UI_MESSAGE_TYPE::kForceHide:
					EndStage("closed");
					g_open = false;
					g_closedAt = GetTickCount64();
					FlushRebuild(true);	// 2.2: EndStage's flush is skipped while the last frame's redraw is still queued
					return RE::UI_MESSAGE_RESULTS::kHandled;
				default:
					return RE::IMenu::ProcessMessage(a_message);
				}
			}

			void AdvanceMovie(float a_timeDelta, std::uint64_t a_time) override
			{
				if (const char * why = g_closeAsk.exchange(nullptr)) {
					if (m_built && !m_closing && std::strcmp(why, "hotkey") == 0)
						TryClose(why);	// 2.10: the = / - key asks first when CLOSET has changes
					else
						RequestClose(why);
				}
				if (m_built && m_staged && !m_closing)
					Tick();
				else if (!m_built && !m_closing) {
					RE::SendHUDMessage::ShowHUDMessage("服装幻化：缺少菜单文件（Interface\\WastelandWardrobe.swf）。", nullptr, false, false);
					RequestClose("no movie");
				}
				RE::IMenu::AdvanceMovie(a_timeDelta, a_time);
			}

			// keys are read in Tick (as in our other menus); the game's own handling would call into a code object we don't have
			void OnButtonEvent(const RE::ButtonEvent *) override {}

			void OnRemovedFromMenuStack() override
			{
				EndStage("removed from the menu stack");
				RE::IMenu::OnRemovedFromMenuStack();
			}

			// ---------------------------------------------------------- called by the movie's event handlers
			void OnClick(const std::string & name);
			void OnOver(const std::string & name, bool over);
			void OnWheel(const std::string & name, double delta);
			void OnDown(const std::string & name);
			void OnTextChange(const std::string & name);

			void RequestClose(const char * why)
			{
				if (m_closing)
					return;
				m_closing = true;
				_MESSAGE("menu: closing (%s)", why);
				EndStage(why);
				if (auto * q = RE::UIMessageQueue::GetSingleton())
					q->AddMessage(kMenuName, RE::UI_MESSAGE_TYPE::kHide);
			}

		private:
			// ---------------------------------------------------------- building the controls
			MovieRoot * R() { return Root(uiMovie.get()); }

			Value Format(std::uint32_t color, int size, bool bold, const char * align = "left")
			{
				Value f;
				R()->CreateObject(&f, "flash.text.TextFormat");
				if (!f.Ok())
					return f;
				SetStr(R(), f, "font", "$MAIN_Font");
				SetNum(f, "size", size);
				SetNum(f, "color", static_cast<double>(color));
				SetBool(f, "bold", bold);
				SetStr(R(), f, "align", align);
				return f;
			}

			Value Text(Value & parent, const Value & fmt, double x, double y, double w, double h, const std::string & s = "")
			{
				Value tf;
				R()->CreateObject(&tf, "flash.text.TextField");
				if (!tf.Ok())
					return tf;
				SetBool(tf, "embedFonts", true);
				tf.Set("defaultTextFormat", fmt);
				SetNum(tf, "x", x);
				SetNum(tf, "y", y);
				SetNum(tf, "width", w);
				SetNum(tf, "height", h);
				SetBool(tf, "selectable", false);
				SetBool(tf, "multiline", false);
				SetBool(tf, "wordWrap", false);
				SetBool(tf, "mouseEnabled", false);
				SetStr(R(), tf, "text", s);
				Call1(parent, "addChild", tf);
				return tf;
			}

			Value Clip(Value & parent, const std::string & name, double x, double y)
			{
				Value c;
				R()->CreateObject(&c, "flash.display.MovieClip");
				if (!c.Ok())
					return c;
				SetStr(R(), c, "name", name);
				SetNum(c, "x", x);
				SetNum(c, "y", y);
				Call1(parent, "addChild", c);
				return c;
			}

			// a clickable clip (no label); its name is what OnClick gets
			Value Hot(Value & parent, const std::string & name, double x, double y)
			{
				Value b = Clip(parent, name, x, y);
				SetBool(b, "buttonMode", true);
				SetBool(b, "mouseChildren", false);
				AddListener(R(), b, "click", m_onClick);
				return b;
			}

			// a box with a centred label
			Value Button(Value & parent, const std::string & name, double x, double y, double w, const std::string & label, bool smallText = false)
			{
				Value b = Hot(parent, name, x, y);
				if (!b.Ok())
					return b;
				Box(b, 0, 0, w, kBtnH, 0x000000, 0.55, 0.85);
				Value tf = Text(b, smallText ? m_fBtnSmall : m_fBtn, 0, smallText ? 4 : 3, w, kBtnH - 2, label);
				m_labels[name] = tf;
				m_buttons[name] = b;
				m_btnW[name] = w;
				return b;
			}

			// a selected tab / a toggle that is on: filled amber background
			void Highlight(const std::string & button, bool on)
			{
				auto it = m_buttons.find(button);
				if (it == m_buttons.end())
					return;
				Clear(it->second);
				if (on)
					Box(it->second, 0, 0, m_btnW[button], kBtnH, 0x8C6418, 0.95, 1.0, kAccent);
				else
					Box(it->second, 0, 0, m_btnW[button], kBtnH, 0x000000, 0.55, 0.85);
			}

			void SetLabel(const std::string & button, const std::string & text)
			{
				auto it = m_labels.find(button);
				if (it != m_labels.end())
					SetStr(R(), it->second, "text", text);
			}

			void ShowButton(const std::string & button, bool on)
			{
				auto it = m_buttons.find(button);
				if (it != m_buttons.end())
					Show(it->second, on);
			}

			void Show(Value & v, bool on) { SetBool(v, "visible", on); }
			void Color(Value & tf, std::uint32_t c) { SetNum(tf, "textColor", static_cast<double>(c)); }

			void Build();
			void BuildRowsView();
			void BuildPickerView();
			void BuildOutfitsView();
			void BuildWho();

			// icons drawn with the movie's graphics
			void DrawEye(Value & clip, bool hidden);
			void DrawStar(Value & clip, bool on);

			// ---------------------------------------------------------- views
			void SetView(View v);
			void RefreshRows();
			void RefreshPicker();
			void RefreshMods();
			void RefreshOutfits();
			void ShowOutTip();	// 2.11
			void OpenOther(int idx);	// 2.11: -1 closes
			void RefreshWho();
			void RefreshTop();
			void Status(const std::string & s) { SetStr(R(), m_status, "text", s); }

			void OpenPicker(int row);
			void ClosePicker(bool keep);
			void FitItems();	// m_fit for the target's race
			// 2.5: CLOSET - every item in one list; a click asks which body area, then the list stays open
			void OpenCloset();
			void OpenSlots(int item);
			void CloseSlots(bool picked);
			void RefreshSlots();
			void PutOn(int line);	// line in the pop-up, -1 = the item's own (MATCH) area
			// 2.10: CLOSET is a draft (m_pickBase) on top of WEARING; APPLY makes it the kept look
			enum class Leave { kNone, kRows, kOutfits, kClose, kTarget };
			bool        InCloset() const { return m_view == View::kPicker && m_closet; }
			bool        ClosetDirty() const;
			void        ShowKept();	// draw the kept look, or the CLOSET draft while in CLOSET
			Look        TakeOffLook(RE::TESObjectARMO * item) const;	// the draft with this item taken off
			std::string BackTo(RE::TESObjectARMO * item) const;	// what taking it off brings back (for the status line)
			void        TakeOff(RE::TESObjectARMO * item);
			void        SetDraft(const Look & l);
			void        ApplyCloset();
			bool        AskLeave(Leave what, std::uint32_t id = 0, const char * why = nullptr);	// true = asked (wait)
			void        EndLeave(int choice);	// 0 APPLY, 1 DISCARD, 2 BACK
			void        DoLeave(Leave what, std::uint32_t id, const char * why);
			void        TryClose(const char * why);	// X / Esc / Tab / hotkey: asks first when CLOSET has changes
			bool        IsNewInDraft(RE::TESObjectARMO * a) const;
			bool AnyArea() const { return m_anySlot || m_closet; }
			void Filter();
			void FilterMods();
			void OpenMods(bool open);
			void PreviewHover();

			void OpenWho(bool open);
			// 2.0: STYLE dropdown on a row
			void BuildStyleDrop();
			void OpenStyle(int row);
			void CloseStyle(bool keepPreview);
			void RefreshStyle();
			void PickStyle(int line);
			void PreviewStyleHover();
			void OpenLight(bool open);
			void OpenHelp(bool open);
			void BuildHelp(int fs);
			void Arrow(const std::string & button);
			void SetTarget(std::uint32_t id);
			RE::Actor * Target() { return ActorByID(m_target); }
			Look        TargetLook() { return GetLook(m_target); }

			void   SaveOutfit(bool full);
			Outfit MakeOutfit(const std::string & name, bool full);
			void SortOutfits();

			// text boxes
			void BeginTyping(Value & tf);
			void EndTyping();
			void TextEntry(bool on);

			// ---------------------------------------------------------- stage (camera, input block, HUD, AI pause, light, freeze)
			void BeginStage();
			void EndStage(const char * why);
			void Relight();
			void Tick();
			void CameraTick();
			void LightTick();
			void FreezeTick();
			void Preset(int p);
			void Pause(std::uint32_t id);
			void Unpause();
			void SetLight(LightMode m);

			bool m_built = false;
			bool m_staged = false;
			bool m_closing = false;

			// controls
			Value m_root, m_panel, m_stageHit, m_status, m_title;
			Value m_fTitle, m_fText, m_fDim, m_fBtn, m_fBtnSmall, m_fAccent, m_fBox, m_fTag;
			Value m_onClick, m_onOver, m_onWheel, m_onDown, m_onChange;
			std::unordered_map<std::string, Value> m_labels, m_buttons;
			std::unordered_map<std::string, double> m_btnW;

			Value m_rowsView, m_pickView, m_outView;
			struct RowUI
			{
				Value clip, group, item, eye;	// 2.6: one line (area, what is drawn); the real item is in the hover box
			};
			Value m_rowTip, m_tipTitle, m_tipReal, m_tipInfo;	// 2.6: hover box under a WEARING row
			Value m_infoPanel, m_infoTitle, m_infoText;	// 2.8: INFO panel
			bool  m_infoOpen = false;
			void  OpenInfo(int row);	// -1 closes
			int   m_rowHover = -1;	// pool index of the row under the mouse
			void  ShowRowTip();
			RowUI m_rowUI[kRowPool];
			struct ResUI
			{
				Value clip, name, mod, tag, worn, brush;	// tag: 2.3 STYLES mark (2.12: unused), worn: 2.6 WORN mark, brush: 2.12 styles icon
			};
			ResUI m_resUI[kResPool];
			Value m_pickTitle, m_search, m_searchBox, m_pickBar;
			Value m_modDrop, m_modSearch, m_modBox;
			ResUI m_modUI[kModPool];
			struct OutUI
			{
				Value clip, star, name, tag, items;
			};
			OutUI m_outUI[kOutPool];
			Value m_nameBox, m_name;
			Value m_whoDrop;
			Value m_lightDrop;
			Value m_styleDrop;
			ResUI m_styleUI[kStylePool];
			bool  m_styleOpen = false;
			Look  StyleAllPieces(Look l, int line);	// 2.6: ALL PIECES - the same style on every other shown piece that has it
			int   m_styleAllCount = 0;	// pieces the last StyleAllPieces changed
			int   m_styleRow = -1;	// index into m_rows
			bool  m_styleRowShown = false;	// the row shows a look item (else: the real item, styled as a copy)
			RE::TESObjectARMO * m_styleItem = nullptr;
			Look  m_styleBase;	// the look with the item shown, before a style is picked
			std::vector<StyleLine> m_styleLines;
			int   m_styleScroll = 0;
			int   m_styleHover = -1;	// line under the mouse (pool index)
			ULONGLONG m_styleHoverSince = 0;
			std::uint32_t m_stylesSeen = 0;	// StylesMade() when the rows were last drawn
			int   m_stylePreview = -2;	// line being previewed (-1 = the kept look, -2 = nothing yet)
			Value m_helpPanel;
			bool  m_helpOpen = false;
			Value m_resStar[kResPool];
			ResUI m_whoUI[kWhoPool];

			// state
			View             m_view = View::kRows;
			std::uint32_t    m_target = kPlayerID;
			std::vector<Row> m_rows;
			int              m_rowScroll = 0;
			bool             m_allSlots = false;
			int              m_pickRow = -1;
			std::uint32_t    m_pickMask = 0;
			int              m_pickGroupIdx = kOtherGroup;
			std::string      m_pickGroup;
			Look             m_pickBase;
			std::vector<int> m_fit;	// items that fit the target's race (indices into Items())
			RE::TESRace *    m_fitRace = nullptr;
			std::vector<int> m_results;
			int              m_resScroll = 0;
			std::string      m_searchText;
			int              m_modFilter = -1;	// -1 = all plugins
			bool             m_modOpen = false;
			std::string      m_modText;
			std::vector<std::pair<int, int>> m_mods;	// plugin dropdown: (plugin index or -1 = all, item count)
			int              m_modScroll = 0;
			bool             m_anySlot = false;
			bool             m_favOnly = false;
			bool             m_lightOpen = false;
			int              m_hover = -1;	// result row under the mouse (pool index), -1 = none
			ULONGLONG        m_hoverSince = 0;
			int              m_previewItem = -2;	// item index being previewed (-1 = base look, -2 = nothing yet)
			bool             m_barDrag = false;
			int              m_outScroll = 0;
			int              m_outHover = -1;	// 2.11: OUTFITS row under the mouse (hover box)
			int              m_otherRow = -1;	// 2.11: outfit (index into Outfits()) whose OTHER list is open
			Value            m_outTip, m_outTipTitle, m_outTipText, m_otherDrop;
			int              m_renameIndex = -1;
			int              m_deleteConfirm = -1;
			int              m_overConfirm = -1;	// outfit waiting for a second click to be saved over
			int              m_keyCapture = -1;	// 2.0: outfit whose KEY waits for a key press
			bool             m_capWas[256] = {};
			void             StartKeyCapture(int idx);
			void             StopKeyCapture();
			void             AssignKey(std::uint32_t combo);
			bool             m_holsterCapture = false;	// 2.5: KEY on the HOLSTERED WEAPONS row waits for a key press
			void             StartHolsterCapture();
			void             AssignHolsterKey(std::uint32_t combo);
			// 2.5: CLOSET
			bool             m_closet = false;	// the picker is the CLOSET (all items, no row)
			Look             m_closetApplied;	// 2.10: the kept look when CLOSET opened (or last APPLY)
			Look             m_closetBase;	// 2.10: what taking an item off goes back to (applied, or all hidden after HIDE ALL)
			bool             m_changesOnly = false;	// 2.10: CHANGES filter
			bool             m_leaveOpen = false;	// 2.10: the APPLY / DISCARD / BACK box
			Leave            m_leave = Leave::kNone;
			std::uint32_t    m_leaveTarget = 0;
			const char *     m_leaveWhy = nullptr;
			Value            m_leaveBox, m_leaveText;
			bool             m_slotOpen = false;	// the slot pop-up is open
			int              m_slotItem = -1;	// item (index into Items()) the pop-up is for
			std::vector<int> m_slotGroups;	// pop-up lines: kGroups index each
			Value            m_slotDrop, m_slotTitle;
			struct SlotUI
			{
				Value clip, area, now, tag;
			};
			SlotUI           m_slotUI[kSlotPool];
			bool             m_whoOpen = false;
			std::vector<WhoLine> m_who;
			int              m_whoScroll = 0;
			Value *          m_typing = nullptr;	// text field being typed in
			bool             m_textEntry = false;

			// keys (edge detection)
			bool m_escWas = true, m_tabWas = true, m_enterWas = true;

			// stage
			Cam           m_cam = Cam::kOff;
			ULONGLONG     m_camSince = 0;
			bool          m_wasFirstPerson = false;
			bool          m_weEnteredFree = false;
			float         m_savedFOV = 0;
			bool          m_inputBlocked = false;
			bool          m_inputWasBlocked = false;
			bool          m_hudHidden = false;
			bool          m_hudWasVisible = true;
			float         m_yaw = 0, m_dist = 210, m_height = 70;
			bool          m_dragging = false;
			bool          m_panning = false;	// 2.8: middle mouse held - the camera slides
			float         m_pan = 0;	// sideways offset of the camera (game units)
			double        m_panX = 0, m_panY = 0;
			double        m_dragX = 0, m_dragY = 0;
			RE::NiPoint3  m_camPos{};
			std::uint32_t m_paused = 0;	// NPC whose AI we paused
			LightMode     m_light = LightMode::kOff;
			RE::NiPoint3  m_lightAt{};
			ULONGLONG     m_lightSent = 0;
			bool          m_freeze = false;	// FREEZE button
			bool          m_frozen = false;	// time stopped right now
			bool          m_keepCam = false;	// EDIT LOOKS: the camera stays on for LooksMenu
			ULONGLONG     m_refreezeAt = 0;
		};

		// shown items taken off by the eye (hide), per person, so showing the row again brings them back (session only)
		std::unordered_map<std::uint32_t, std::vector<RE::TESObjectARMO *>> s_hiddenShown;

		// forget remembered items that touch these slots (0 = all of them) for this person
		void ForgetHiddenShown(std::uint32_t target, std::uint32_t mask)
		{
			auto it = s_hiddenShown.find(target);
			if (it == s_hiddenShown.end())
				return;
			if (mask)
				std::erase_if(it->second, [mask](RE::TESObjectARMO * a) { return (a->bipedModelData.bipedObjectSlots & mask) != 0; });
			if (!mask || it->second.empty())
				s_hiddenShown.erase(it);
		}

		// remembered for the session
		bool      s_allSlots = false;
		bool      s_styleAll = false;	// 2.6: ALL PIECES in the STYLE list (session)
		bool      s_freeze = false;
		LightMode s_light = LightMode::kOff;

		// ---------------------------------------------------------------------- event handlers (from the movie)
		std::string TargetName(Value * args, std::uint32_t n)
		{
			if (n < 1)
				return {};
			Value target;
			if (!args[0].Get("currentTarget", &target))
				return {};
			return GetStr(target, "name");
		}

		class ClickFn : public Handler
		{
		public:
			void Run(MovieView *, Value * args, std::uint32_t n) override
			{
				if (g_menu)
					g_menu->OnClick(TargetName(args, n));
			}
		};
		class OverFn : public Handler
		{
		public:
			void Run(MovieView *, Value * args, std::uint32_t n) override
			{
				if (g_menu && n >= 1)
					g_menu->OnOver(TargetName(args, n), GetStr(args[0], "type") == "rollOver");
			}
		};
		class WheelFn : public Handler
		{
		public:
			void Run(MovieView *, Value * args, std::uint32_t n) override
			{
				if (g_menu && n >= 1)
					g_menu->OnWheel(TargetName(args, n), GetNum(args[0], "delta"));
			}
		};
		class DownFn : public Handler
		{
		public:
			void Run(MovieView *, Value * args, std::uint32_t n) override
			{
				if (g_menu)
					g_menu->OnDown(TargetName(args, n));
			}
		};
		class ChangeFn : public Handler
		{
		public:
			void Run(MovieView *, Value * args, std::uint32_t n) override
			{
				if (g_menu)
					g_menu->OnTextChange(TargetName(args, n));
			}
		};

		// ---------------------------------------------------------------------- building
		void WardrobeMenu::Build()
		{
			if (!R() || !GetVar(uiMovie.get(), "root", &m_root) || !m_root.Ok()) {
				_MESSAGE("menu: ERROR - the movie has no root object");
				return;
			}
			MakeFunction<ClickFn>(&m_onClick, R());
			MakeFunction<OverFn>(&m_onOver, R());
			MakeFunction<WheelFn>(&m_onWheel, R());
			MakeFunction<DownFn>(&m_onDown, R());
			MakeFunction<ChangeFn>(&m_onChange, R());

			const int fs = g_set.fontSize;
			m_fTitle = Format(kWhite, fs + 7, true);
			m_fText = Format(kText, fs, false);
			m_fDim = Format(kDim, fs - 3, false);
			m_fBtn = Format(kWhite, fs - 2, true, "center");
			m_fBtnSmall = Format(kWhite, fs - 4, true, "center");
			m_fAccent = Format(kAccent, fs, true);
			m_fBox = Format(kWhite, fs, false);
			m_fTag = Format(kAmber, fs - 4, true);
			if (!m_fText.Ok()) {
				_MESSAGE("menu: ERROR - could not create text formats");
				return;
			}

			// the character area: drag to turn, wheel to zoom (under the panel, so clicks on the panel don't reach it)
			m_stageHit = Clip(m_root, "stage", 0, 0);
			Box(m_stageHit, 0, 0, kW, kH, 0x000000, 0.0, 0.0);
			AddListener(R(), m_stageHit, "mouseDown", m_onDown);
			AddListener(R(), m_stageHit, "mouseWheel", m_onWheel);

			m_panel = Clip(m_root, "panel", kPX, kPY);
			Box(m_panel, 0, 0, kPW, kPH, 0x000000, 0.78, 0.5);
			AddListener(R(), m_panel, "mouseDown", m_onDown);
			m_title = Text(m_panel, m_fTitle, 16, 10, 300, 34, "服装幻化");
			Button(m_panel, "lookToggle", kPW - 16 - 30 - 8 - 120, 14, 120, "外观：开");
			Button(m_panel, "close", kPW - 16 - 30, 14, 30, "X");
			Button(m_panel, "tabRows", 16, 62, 104, "穿着");
			Button(m_panel, "tabCloset", 126, 62, 104, "衣柜");	// 2.5 (2.6: before OUTFITS)
			Button(m_panel, "tabOutfits", 236, 62, 104, "套装");
			Button(m_panel, "who", 346, 62, kPW - 16 - 346, "");
			Arrow("who");
			{
				Value line = Clip(m_panel, "line", 0, 0);
				Box(line, 16, 96, kPW - 32, 1, 0xFFFFFF, 0.35, 0.0);
			}
			m_status = Text(m_panel, m_fDim, 16, kStatusY + 4, 340, 20, "");
			Text(m_panel, m_fDim, 16, kPH - 26, kPW - 32, 20, "拖动旋转（上下拖动移动视角）  中键平移  滚轮缩放  Esc / Tab 关闭");

			// camera presets bottom right, light and freeze top right (screen corners)
			Button(m_root, "camFull", kW - 24 - 3 * 92, kH - 24 - kBtnH, 86, "全身");
			Button(m_root, "camUpper", kW - 24 - 2 * 92, kH - 24 - kBtnH, 86, "上半身");
			Button(m_root, "camHead", kW - 24 - 92, kH - 24 - kBtnH, 86, "头部");
			// top right, right to left: ? (help), LIGHT, FREEZE, EDIT LOOKS
			constexpr double kHelpW = 30, kTR = kW - 24 - kHelpW - 8;	// right edge of LIGHT
			Button(m_root, "help", kW - 24 - kHelpW, 24, kHelpW, "?");
			Button(m_root, "light", kTR - 150, 24, 150, "灯光：关");
			Arrow("light");
			m_lightDrop = Clip(m_root, "lightDrop", kTR - 220, 24 + kBtnH + 2);
			Box(m_lightDrop, 0, 0, 220, 4 * kResH + 8, 0x0A0A0A, 0.97, 0.9);
			for (int i = 0; i < 4; ++i) {
				Value r = Hot(m_lightDrop, "lt" + std::to_string(i), 4, 4 + i * kResH);
				Box(r, 0, 0, 212, kResH - 2, 0x303030, i % 2 ? 0.0 : 0.3, 0.0);
				Text(r, m_fText, 8, 2, 200, 24, kLightItems[i]);
			}
			Show(m_lightDrop, false);
			Button(m_root, "freeze", kTR - 150 - 8 - 130, 24, 130, "冻结：关");
			Button(m_root, "editLooks", kTR - 150 - 8 - 130 - 8 - 130, 24, 130, "编辑外貌");
			BuildHelp(fs);	// last, so it sits on top of everything

			BuildRowsView();
			BuildPickerView();
			BuildOutfitsView();
			BuildWho();

			// font check: if the game font isn't reachable from this movie, text has no width
			const double tw = GetNum(m_title, "textWidth", -1);
			_MESSAGE("menu: controls built (title text width %.0f%s)", tw, tw <= 0 ? " - FONT NOT FOUND, text will be invisible" : "");
			// 2.10: leaving CLOSET with changes not applied - APPLY / DISCARD / BACK (on top of everything)
			// 2.11: a plain clip (a Hot has mouseChildren off, so its buttons never got clicks); the back is its own Hot
			m_leaveBox = Clip(m_root, "leaveBox", kPX + 50, kPY + 250);
			{
				Value back = Hot(m_leaveBox, "leaveBg", 0, 0);
				SetBool(back, "buttonMode", false);
				Box(back, 0, 0, kPW - 100, 118, 0x0A0A0A, 0.98, 1.0, kAccent);
			}
			Text(m_leaveBox, m_fAccent, 16, 10, kPW - 132, 24, "衣柜中有未应用的改动");
			m_leaveText = Text(m_leaveBox, m_fText, 16, 38, kPW - 132, 24, "");
			{
				const double bw = 110, gap = 10, x0 = (kPW - 100 - 3 * bw - 2 * gap) / 2;
				Button(m_leaveBox, "leaveApply", x0, 78, bw, "应用", true);
				Button(m_leaveBox, "leaveDiscard", x0 + bw + gap, 78, bw, "放弃", true);
				Button(m_leaveBox, "leaveBack", x0 + 2 * (bw + gap), 78, bw, "返回", true);
			}
			Show(m_leaveBox, false);
			m_built = true;
			s_allSlots = g_set.showEmptySlots;	// Chinese build: the ini sets the start state, the button changes it for the session
			m_allSlots = s_allSlots;
			SetView(View::kRows);
		}

		void WardrobeMenu::BuildRowsView()
		{
			m_rowsView = Clip(m_panel, "rowsView", 0, 0);
			AddListener(R(), m_rowsView, "mouseWheel", m_onWheel);
			Button(m_rowsView, "allSlots", kPW - 16 - 30 - 8 - 120 - 8 - 130, 14, 130, "空槽位：显示");	// Chinese build: list empty slots or not
			for (int i = 0; i < kRowPool; ++i) {
				const double y = kContentY + i * kRowH;
				auto & r = m_rowUI[i];
				// 2.6: one line per area: AREA | what is drawn | STYLE | eye | CHANGE | reset arrow | INFO (2.9: far right)
				r.clip = Clip(m_rowsView, "row" + std::to_string(i), 0, y);
				AddListener(R(), r.clip, "rollOver", m_onOver);
				AddListener(R(), r.clip, "rollOut", m_onOver);
				r.group = Text(r.clip, m_fDim, 22, 7, 118, 20);
				r.item = Text(r.clip, m_fText, 142, 4, 246, 24);
				const std::string n = std::to_string(i);
				Button(r.clip, "sty" + n, 316, 4, 50, "样式", true);	// 2.0: only on rows whose item has styles
				r.eye = Hot(r.clip, "eye" + n, 370, 4);
				Button(r.clip, "chg" + n, 410, 4, 58, "更换", true);
				Button(r.clip, "rst" + n, 472, 4, 28, "", true);	// RESET, drawn as an arrow below
				Button(r.clip, "hk" + n, 410, 4, 58, "按键 -", true);	// 2.9: same width as CHANGE	// 2.5: HOLSTERED WEAPONS row only
				if (auto it = m_buttons.find("rst" + n); it != m_buttons.end()) {
					Value g;
					if (it->second.Get("graphics", &g)) {	// 2.8: a round undo arrow (most of a circle + a filled arrow head)
						const double cx = 14, cy = 12, rad = 6.5, a0 = -0.9, sweep = 4.6;
						CallN(g, "lineStyle", { 2.2, static_cast<double>(kWhite), 1.0 });
						for (int k = 0; k <= 18; ++k) {
							const double a = a0 + k * (sweep / 18.0);
							const double px = cx + rad * std::cos(a), py = cy + rad * std::sin(a);
							if (k == 0)
								CallN(g, "moveTo", { px, py });
							else
								CallN(g, "lineTo", { px, py });
						}
						Call0(g, "lineStyle");
						// head at the start of the arc, pointing back along it (anticlockwise on screen)
						const double px = cx + rad * std::cos(a0), py = cy + rad * std::sin(a0);
						const double dx = std::sin(a0), dy = -std::cos(a0);	// unit tangent, anticlockwise
						const double nx = -dy, ny = dx;
						CallN(g, "beginFill", { static_cast<double>(kWhite), 1.0 });
						CallN(g, "moveTo", { px + dx * 4.5, py + dy * 4.5 });
						CallN(g, "lineTo", { px - dx * 1.5 + nx * 4.0, py - dy * 1.5 + ny * 4.0 });
						CallN(g, "lineTo", { px - dx * 1.5 - nx * 4.0, py - dy * 1.5 - ny * 4.0 });
						CallN(g, "lineTo", { px + dx * 4.5, py + dy * 4.5 });
						Call0(g, "endFill");
					}
				}
				// 2.8: INFO - an "i" in a circle; opens the area's details
				{
					Value inf = Hot(r.clip, "inf" + n, 504, 4);	// 2.9: far right, same place on every row
					Box(inf, 0, 0, 22, kBtnH, 0x000000, 0.01, 0.0);	// hit area only
					Value g;
					if (inf.Get("graphics", &g)) {	// 2.9: thin ring, small dot and stem
						CallN(g, "lineStyle", { 1.0, static_cast<double>(kWhite), 0.9 });
						CallN(g, "drawCircle", { 11.0, 12.0, 7.5 });
						Call0(g, "lineStyle");
						CallN(g, "beginFill", { static_cast<double>(kWhite), 0.9 });
						CallN(g, "drawCircle", { 11.0, 8.4, 0.9 });
						CallN(g, "drawRect", { 10.4, 10.6, 1.2, 5.0 });
						Call0(g, "endFill");
					}
					m_buttons["inf" + n] = inf;
				}
			}
			// 2.6: the box under the row the mouse is on: what is drawn, what is really worn, slots and plugin
			m_rowTip = Clip(m_rowsView, "rowTip", 150, 0);
			SetBool(m_rowTip, "mouseEnabled", false);
			SetBool(m_rowTip, "mouseChildren", false);
			Box(m_rowTip, 0, 0, 330, 66, 0x0A0A0A, 0.96, 1.0, kAccent);
			m_tipTitle = Text(m_rowTip, m_fAccent, 10, 4, 312, 22);
			m_tipReal = Text(m_rowTip, m_fText, 10, 24, 312, 22);
			m_tipInfo = Text(m_rowTip, m_fDim, 10, 44, 312, 20);
			Show(m_rowTip, false);
			// 2.8: INFO panel (a click on it closes it)
			m_infoPanel = Hot(m_rowsView, "infoPanel", 40, kContentY + 20);
			Box(m_infoPanel, 0, 0, kPW - 80, 330, 0x0A0A0A, 0.97, 1.0, kAccent);
			m_infoTitle = Text(m_infoPanel, m_fAccent, 14, 8, kPW - 108, 24);
			m_infoText = Text(m_infoPanel, m_fText, 14, 36, kPW - 108, 286);
			SetBool(m_infoText, "multiline", true);
			SetBool(m_infoText, "wordWrap", true);
			Show(m_infoPanel, false);
			Button(m_rowsView, "resetAll", kPW - 16 - 100, kStatusY, 100, "全部重置", true);	// 2.7: ALL SLOTS is gone (every area is listed)
			Button(m_rowsView, "hideAll", kPW - 16 - 100 - 8 - 100, kStatusY, 100, "全部隐藏", true);	// 2.8
			BuildStyleDrop();	// over the rows
		}

		void WardrobeMenu::BuildStyleDrop()
		{
			m_styleDrop = Clip(m_rowsView, "styleDrop", kStyleX, kContentY);
			AddListener(R(), m_styleDrop, "mouseWheel", m_onWheel);
			for (int i = 0; i < kStylePool; ++i) {
				auto & r = m_styleUI[i];
				r.clip = Hot(m_styleDrop, "sl" + std::to_string(i), 4, 36 + i * kResH);	// 2.6: ALL PIECES above the lines
				r.name = Text(r.clip, m_fText, 8, 2, kStyleW - 8 - 110, 24);
				r.mod = Text(r.clip, m_fDim, kStyleW - 8 - 104, 5, 96, 20);
				AddListener(R(), r.clip, "rollOver", m_onOver);
				AddListener(R(), r.clip, "rollOut", m_onOver);
				AddListener(R(), r.clip, "mouseWheel", m_onWheel);
			}
			Button(m_styleDrop, "styleAll", 4, 6, 160, "所有部件：关", true);	// 2.6
			Show(m_styleDrop, false);
		}

		// the STYLE list of a row: per mod slot a heading, Default, then each style. Hover previews, a click picks.
		void WardrobeMenu::OpenStyle(int row)
		{
			CloseStyle(false);
			if (row < 0 || row >= static_cast<int>(m_rows.size()) || m_rows[row].weapons)
				return;
			const Row & r = m_rows[row];
			RE::TESObjectARMO * item = r.shown ? r.shown : (!r.hidden ? r.real : nullptr);
			const auto & groups = StylesOf(item);
			if (!item || groups.empty())
				return;
			m_styleRow = row;
			m_styleItem = item;
			m_styleRowShown = r.shown != nullptr;
			const Look cur = TargetLook();
			m_styleBase = m_styleRowShown ? cur : WithItem(cur, r.mask, item);	// real gear: a styled copy of it is shown
			m_styleBase.enabled = true;
			m_styleLines.clear();
			for (int gi = 0; gi < static_cast<int>(groups.size()); ++gi) {
				const StyleGroup & g = groups[gi];
				m_styleLines.push_back({ g.label, "", true, gi, nullptr });
				m_styleLines.push_back({ "默认", g.defs.empty() ? "" : Cut(StyleName(g.defs.front()), 14), false, gi, nullptr });
				for (StyleMod * m : g.options)
					m_styleLines.push_back({ StyleName(m), "", false, gi, m });
			}
			m_styleScroll = 0;
			m_styleHover = -1;
			m_stylePreview = -2;
			m_styleOpen = true;
			// under the row, or above it when there's no room below
			const int n = std::min(kStylePool, static_cast<int>(m_styleLines.size()));
			const double h = n * kResH + 42;	// 2.6: + the ALL PIECES line
			const double rowTop = kContentY + (row - m_rowScroll) * kRowH;
			double y = rowTop + kRowH - 6;
			if (y + h > kStatusY - 4)
				y = std::max(kContentY - 8, rowTop - h + 2);
			SetNum(m_styleDrop, "y", y);
			Clear(m_styleDrop);
			Box(m_styleDrop, 0, 0, kStyleW, h, 0x0A0A0A, 0.97, 0.9);
			Show(m_styleDrop, true);
			Show(m_rowTip, false);
			// 2.6: ALL PIECES only means something when other shown pieces have styles; ask for theirs now
			for (auto * a : m_styleBase.show)
				if (a != item)
					HasStyles(a);
			RefreshStyle();
			_MESSAGE("menu: STYLE list for %s (%zu line(s))", FormLabel(item).c_str(), m_styleLines.size());
			Status(m_styleRowShown ? "将鼠标停在样式上试穿，点击选择。" : "将鼠标停在样式上试穿，选择后显示带样式的副本。");
		}

		void WardrobeMenu::CloseStyle(bool keepPreview)
		{
			if (!m_styleOpen)
				return;
			m_styleOpen = false;
			Show(m_styleDrop, false);
			if (!keepPreview && m_stylePreview != -2)
				PreviewLook(m_target, nullptr);	// back to the kept look
			m_stylePreview = -2;
			m_styleHover = -1;
			m_styleRow = -1;
			m_styleItem = nullptr;
		}

		void WardrobeMenu::RefreshStyle()
		{
			const int maxScroll = std::max(0, static_cast<int>(m_styleLines.size()) - kStylePool);
			m_styleScroll = std::clamp(m_styleScroll, 0, maxScroll);
			const auto * cur = m_styleBase.StyleOf(m_styleItem);
			for (int i = 0; i < kStylePool; ++i) {
				auto & ui = m_styleUI[i];
				const int idx = m_styleScroll + i;
				Clear(ui.clip);
				if (idx >= static_cast<int>(m_styleLines.size())) {
					Show(ui.clip, false);
					continue;
				}
				Show(ui.clip, true);
				const StyleLine & L = m_styleLines[idx];
				bool chosen = false;
				if (!L.header) {
					const bool picked = cur && std::find(cur->begin(), cur->end(), L.mod) != cur->end();
					const auto & gs = StylesOf(m_styleItem);
					const StyleGroup * g = L.group >= 0 && L.group < static_cast<int>(gs.size()) ? &gs[L.group] : nullptr;
					const bool anyHere = cur && g && std::any_of(cur->begin(), cur->end(), [g](StyleMod * m) {
						return std::find(g->points.begin(), g->points.end(), StylePoint(m)) != g->points.end();
					});
					chosen = L.mod ? picked : !anyHere;
					const bool hot = i == m_styleHover;
					Box(ui.clip, 0, 0, kStyleW - 8, kResH - 2, chosen || hot ? kAccent : 0x303030, chosen ? 0.25 : hot ? 0.15 : (i % 2 ? 0.0 : 0.3), 0.0);
				}
				SetStr(R(), ui.name, "text", L.header ? L.text : "   " + Cut(L.text, 34));
				Color(ui.name, L.header ? kAccent : kText);
				SetStr(R(), ui.mod, "text", L.note);
			}
			SetLabel("styleAll", s_styleAll ? "所有部件：开" : "所有部件：关");
			Highlight("styleAll", s_styleAll);
		}

		// 2.6: ALL PIECES - every other shown piece with a style of the same name in the same group (TYPE / PAINT) gets
		// it too ("Default" puts their default back). Pieces without it are left alone.
		Look WardrobeMenu::StyleAllPieces(Look l, int line)
		{
			m_styleAllCount = 0;
			if (!s_styleAll || !m_styleRowShown || line < 0 || line >= static_cast<int>(m_styleLines.size()))
				return l;
			const StyleLine & L = m_styleLines[line];
			const auto & mine = StylesOf(m_styleItem);
			if (L.header || L.group < 0 || L.group >= static_cast<int>(mine.size()))
				return l;
			const std::string label = mine[L.group].label;
			const std::string want = L.mod ? Lower(Trim(StyleName(L.mod))) : std::string();
			const std::vector<RE::TESObjectARMO *> pieces = l.show;
			for (auto * a : pieces) {
				if (a == m_styleItem)
					continue;
				const auto & gs = StylesOf(a, true);
				for (const auto & g : gs) {
					if (g.label != label)
						continue;
					if (!L.mod) {
						l = WithGroupStyle(l, a, g, nullptr);
						++m_styleAllCount;
						break;
					}
					auto it = std::find_if(g.options.begin(), g.options.end(), [&want](StyleMod * m) { return Lower(Trim(StyleName(m))) == want; });
					if (it != g.options.end()) {
						l = WithGroupStyle(l, a, g, *it);
						++m_styleAllCount;
					}
					break;
				}
			}
			return l;
		}

		void WardrobeMenu::PickStyle(int line)
		{
			if (!m_styleOpen || line < 0 || line >= static_cast<int>(m_styleLines.size()) || m_styleLines[line].header)
				return;
			const StyleLine L = m_styleLines[line];
			RE::TESObjectARMO * item = m_styleItem;
			if (!m_styleRowShown && !L.mod) {	// Default on real gear: nothing to change
				CloseStyle(false);
				return;
			}
			const auto & gs = StylesOf(item);
			if (L.group < 0 || L.group >= static_cast<int>(gs.size()))
				return;
			Look l = StyleAllPieces(WithGroupStyle(m_styleBase, item, gs[L.group], L.mod), line);
			l.enabled = true;
			const int others = m_styleAllCount;
			_MESSAGE("menu: style %s on %s for %08X%s", L.mod ? FormLabel(L.mod).c_str() : "default", FormLabel(item).c_str(), m_target,
				others ? (" (+" + std::to_string(others) + " other piece(s), ALL PIECES)").c_str() : "");
			SetLook(m_target, l, "style");
			CloseStyle(true);
			RefreshRows();
			RefreshTop();
			std::string msg = L.mod ? L.text + " 已选用" : "已恢复默认样式";
			if (others)
				msg += "，共 " + std::to_string(others + 1) + " 件部件";
			Status(msg + "。");
		}

		// hover preview in the STYLE list: the style under the mouse is drawn after a short rest
		void WardrobeMenu::PreviewStyleHover()
		{
			if (!m_styleOpen || GetTickCount64() - m_styleHoverSince < static_cast<ULONGLONG>(g_set.hoverDelayMs))
				return;
			int want = -1;
			if (m_styleHover >= 0) {
				const int idx = m_styleScroll + m_styleHover;
				if (idx < static_cast<int>(m_styleLines.size()) && !m_styleLines[idx].header)
					want = idx;
			}
			if (want == m_stylePreview || (want < 0 && m_stylePreview == -2))
				return;
			m_stylePreview = want;
			if (want < 0)
				PreviewLook(m_target, nullptr);
			else {
				const StyleLine & L = m_styleLines[want];
				const auto & gs = StylesOf(m_styleItem);
				if (L.group < 0 || L.group >= static_cast<int>(gs.size()))
					return;
				Look l = StyleAllPieces(WithGroupStyle(m_styleBase, m_styleItem, gs[L.group], L.mod), want);
				l.enabled = true;
				PreviewLook(m_target, &l);
			}
			RebuildSoon();	// 2.3
		}

		void WardrobeMenu::BuildPickerView()
		{
			m_pickView = Clip(m_panel, "pickView", 0, 0);
			m_pickTitle = Text(m_pickView, m_fAccent, 16, kContentY - 4, 420, 24);
			Button(m_pickView, "pickBack", kPW - 16 - 80, kContentY - 6, 80, "返回");
			Button(m_pickView, "matchMode", kPW - 16 - 120, kContentY - 6, 120, "匹配：开");	// 2.6: CLOSET only
			// search box
			Text(m_pickView, m_fDim, 16, kContentY + 32, 70, 20, "搜索");
			m_searchBox = Hot(m_pickView, "searchBox", 86, kContentY + 28);
			Box(m_searchBox, 0, 0, 330, 26, 0x000000, 0.8, 0.9);
			m_search = Text(m_pickView, m_fBox, 90, kContentY + 30, 322, 24);
			SetStr(R(), m_search, "name", "search");
			SetNum(m_search, "maxChars", 40);
			AddListener(R(), m_search, "change", m_onChange);
			Button(m_pickView, "searchClear", 420, kContentY + 29, 26, "X", true);
			// plugin filter + any slot
			Button(m_pickView, "modFilter", 16, kContentY + 62, 236, "插件：全部");
			Arrow("modFilter");
			Button(m_pickView, "anySlot", 258, kContentY + 62, 126, "任意槽位：关", true);
			Button(m_pickView, "favOnly", 390, kContentY + 62, 134, "仅看收藏：关", true);
			// 2.10: CLOSET only - CHANGES filter where ANY SLOT sits in the row picker, and the bottom buttons
			Button(m_pickView, "changes", 258, kContentY + 62, 126, "仅看改动：关", true);
			Button(m_pickView, "closetHide", kPW - 16 - 3 * 90 - 2 * 6, kStatusY, 90, "全部隐藏", true);
			Button(m_pickView, "closetReset", kPW - 16 - 2 * 90 - 6, kStatusY, 90, "全部重置", true);
			Button(m_pickView, "closetApply", kPW - 16 - 90, kStatusY, 90, "应用", true);
			// results
			for (int i = 0; i < kResPool; ++i) {
				auto & r = m_resUI[i];
				r.clip = Hot(m_pickView, "res" + std::to_string(i), 12, kResY + i * kResH);
				r.name = Text(r.clip, m_fText, 30, 2, 298, 24);
				r.tag = Text(r.clip, m_fTag, 274, 5, 54, 20);	// 2.3: "样式" when the item has workbench styles
				r.worn = Text(r.clip, m_fTag, 206, 5, 66, 20);	// 2.6: "已穿" when it is on the character now (2.9: own fixed column)
				r.mod = Text(r.clip, m_fDim, 330, 5, kResW - 334, 20);
				// 2.12: STYLES is a small amber paintbrush (drawn upright around 0,0, then turned 45 degrees)
				r.brush = Clip(r.clip, "brush" + std::to_string(i), 317, 12);
				if (Value g; r.brush.Get("graphics", &g)) {
					const double c = static_cast<double>(kAmber);
					CallN(g, "beginFill", { c, 1.0 });
					CallN(g, "drawRoundRect", { -1.4, 0.5, 2.8, 8.0, 2.8, 2.8 });	// handle
					Call0(g, "endFill");
					CallN(g, "beginFill", { c, 0.75 });
					CallN(g, "drawRect", { -2.4, -1.8, 4.8, 2.6 });	// metal band
					Call0(g, "endFill");
					CallN(g, "beginFill", { c, 1.0 });	// bristles
					CallN(g, "moveTo", { -2.4, -1.6 });
					CallN(g, "curveTo", { -2.4, -6.5, 0.0, -8.6 });
					CallN(g, "curveTo", { 2.4, -6.5, 2.4, -1.6 });
					CallN(g, "lineTo", { -2.4, -1.6 });
					Call0(g, "endFill");
				}
				SetNum(r.brush, "rotation", 45.0);
				Show(r.brush, false);
				AddListener(R(), r.clip, "rollOver", m_onOver);
				AddListener(R(), r.clip, "rollOut", m_onOver);
				AddListener(R(), r.clip, "mouseWheel", m_onWheel);
			}
			// stars on top of the rows (separate clips, so a click on one doesn't pick the item)
			for (int i = 0; i < kResPool; ++i)
				m_resStar[i] = Hot(m_pickView, "rfav" + std::to_string(i), 16, kResY + i * kResH + 1);
			// scroll bar: drag it or press on the track
			m_pickBar = Clip(m_pickView, "pickBar", 12 + kResW + 6, kResY);
			SetBool(m_pickBar, "buttonMode", true);
			AddListener(R(), m_pickBar, "mouseDown", m_onDown);
			AddListener(R(), m_pickBar, "mouseWheel", m_onWheel);

			// plugin dropdown (over the results)
			m_modDrop = Clip(m_pickView, "modDrop", 16, kContentY + 90);
			Box(m_modDrop, 0, 0, kPW - 32, 36 + kModPool * kResH + 8, 0x0A0A0A, 0.97, 0.9);
			AddListener(R(), m_modDrop, "mouseWheel", m_onWheel);
			Text(m_modDrop, m_fDim, 8, 9, 60, 20, "筛选");
			m_modBox = Hot(m_modDrop, "modBox", 64, 5);
			Box(m_modBox, 0, 0, 300, 26, 0x000000, 0.8, 0.9);
			m_modSearch = Text(m_modDrop, m_fBox, 68, 7, 292, 24);
			SetStr(R(), m_modSearch, "name", "modSearch");
			SetNum(m_modSearch, "maxChars", 40);
			AddListener(R(), m_modSearch, "change", m_onChange);
			Button(m_modDrop, "modClose", kPW - 32 - 8 - 80, 6, 80, "关闭", true);
			for (int i = 0; i < kModPool; ++i) {
				auto & r = m_modUI[i];
				r.clip = Hot(m_modDrop, "mod" + std::to_string(i), 4, 36 + i * kResH);
				r.name = Text(r.clip, m_fText, 8, 2, 380, 24);
				r.mod = Text(r.clip, m_fDim, 392, 5, kPW - 32 - 8 - 400, 20);
				AddListener(R(), r.clip, "mouseWheel", m_onWheel);
			}
			Show(m_modDrop, false);

			// 2.5: CLOSET slot pop-up (over the filters and the results)
			constexpr double sw = kPW - 32;
			m_slotDrop = Clip(m_pickView, "slotDrop", 16, kContentY + 58);
			Box(m_slotDrop, 0, 0, sw, 40 + kSlotPool * kSlotH + 8, 0x0A0A0A, 0.97, 0.9);
			AddListener(R(), m_slotDrop, "mouseWheel", m_onWheel);
			m_slotTitle = Text(m_slotDrop, m_fAccent, 8, 8, sw - 16 - 90, 24);
			Button(m_slotDrop, "slotCancel", sw - 8 - 80, 7, 80, "取消", true);
			for (int i = 0; i < kSlotPool; ++i) {
				auto & r = m_slotUI[i];
				r.clip = Hot(m_slotDrop, "slot" + std::to_string(i), 4, 40 + i * kSlotH);
				r.area = Text(r.clip, m_fText, 8, 1, 150, kSlotH);
				r.now = Text(r.clip, m_fDim, 160, 3, 246, 20);
				r.tag = Text(r.clip, m_fTag, 410, 3, sw - 8 - 414, 20);
				AddListener(R(), r.clip, "mouseWheel", m_onWheel);
			}
			Show(m_slotDrop, false);
		}

		void WardrobeMenu::BuildOutfitsView()
		{
			m_outView = Clip(m_panel, "outView", 0, 0);
			Text(m_outView, m_fDim, 16, kContentY + 4, 54, 20, "名称");
			m_nameBox = Hot(m_outView, "nameBox", 64, kContentY);
			Box(m_nameBox, 0, 0, 236, 26, 0x000000, 0.8, 0.9);
			m_name = Text(m_outView, m_fBox, 68, kContentY + 2, 228, 24);
			SetStr(R(), m_name, "name", "outName");
			SetNum(m_name, "maxChars", 40);
			Button(m_outView, "outFull", 306, kContentY + 1, 104, "保存完整外观", true);
			Button(m_outView, "outChanges", 414, kContentY + 1, 110, "仅保存改动", true);
			for (int i = 0; i < kOutPool; ++i) {
				auto & o = m_outUI[i];
				o.clip = Clip(m_outView, "out" + std::to_string(i), 12, kOutY + i * kOutH);
				AddListener(R(), o.clip, "rollOver", m_onOver);	// 2.11: hover box with the outfit's items
				AddListener(R(), o.clip, "rollOut", m_onOver);
				o.star = Hot(o.clip, "fav" + std::to_string(i), 4, 6);
				// 2.11: one line - name and tag only (items in the hover box); KEY, WEAR, OTHER (SAVE OVER / RENAME / DELETE)
				o.name = Text(o.clip, m_fText, 32, 5, 250, 22);
				o.tag = Text(o.clip, m_fTag, 286, 8, 44, 20);
				const std::string n = std::to_string(i);
				// 2.12: WEAR and OTHER narrower (OTHER's label centred left of its arrow)
				Button(o.clip, "key" + n, 332, 6, 58, "按键 -", true);	// 2.0: a key that wears it in game
				Button(o.clip, "wear" + n, 394, 6, 48, "穿上", true);
				Button(o.clip, "oth" + n, 446, 6, 64, "更多", true);
				if (auto it = m_labels.find("oth" + n); it != m_labels.end())
					SetNum(it->second, "width", 50.0);
				Arrow("oth" + n);
			}
			// 2.11: the OTHER list (one, moved under the row's OTHER button)
			m_otherDrop = Clip(m_outView, "otherDrop", 0, 0);
			Box(m_otherDrop, 0, 0, 108, 3 * (kBtnH + 4) + 6, 0x0A0A0A, 0.97, 0.9);
			Button(m_otherDrop, "odOver", 4, 4, 100, "覆盖保存", true);
			Button(m_otherDrop, "odRen", 4, 4 + (kBtnH + 4), 100, "重命名", true);
			Button(m_otherDrop, "odDel", 4, 4 + 2 * (kBtnH + 4), 100, "删除", true);
			Show(m_otherDrop, false);
			// 2.11: hover box
			m_outTip = Clip(m_outView, "outTip", 40, 0);
			SetBool(m_outTip, "mouseEnabled", false);
			SetBool(m_outTip, "mouseChildren", false);
			m_outTipTitle = Text(m_outTip, m_fAccent, 10, 4, 360, 22);
			m_outTipText = Text(m_outTip, m_fText, 10, 26, 360, 300);
			SetBool(m_outTipText, "multiline", true);
			SetBool(m_outTipText, "wordWrap", true);
			Show(m_outTip, false);
			AddListener(R(), m_outView, "mouseWheel", m_onWheel);
		}

		void WardrobeMenu::BuildWho()
		{
			m_whoDrop = Clip(m_panel, "whoDrop", 140, 90);
			Box(m_whoDrop, 0, 0, kPW - 16 - 140, kWhoPool * kResH + 12, 0x0A0A0A, 0.97, 0.9);
			AddListener(R(), m_whoDrop, "mouseWheel", m_onWheel);
			for (int i = 0; i < kWhoPool; ++i) {
				auto & r = m_whoUI[i];
				r.clip = Hot(m_whoDrop, "who" + std::to_string(i), 4, 6 + i * kResH);
				r.name = Text(r.clip, m_fText, 8, 2, 250, 24);
				r.mod = Text(r.clip, m_fDim, 262, 5, kPW - 16 - 140 - 8 - 266, 20);
				AddListener(R(), r.clip, "mouseWheel", m_onWheel);
			}
			Show(m_whoDrop, false);
		}

		void WardrobeMenu::DrawEye(Value & clip, bool hidden)
		{
			Clear(clip);
			Box(clip, 0, 0, 36, kBtnH, hidden ? 0x401010 : 0x000000, 0.75, 0.85, hidden ? kRed : 0xFFFFFF);
			Value g;
			if (!clip.Get("graphics", &g))
				return;
			const double cx = 18, cy = 12;
			const double c = hidden ? kDim : kWhite;
			CallN(g, "lineStyle", { 1.5, c, 1.0 });
			CallN(g, "moveTo", { cx - 11, cy });
			CallN(g, "curveTo", { cx, cy - 10, cx + 11, cy });
			CallN(g, "curveTo", { cx, cy + 10, cx - 11, cy });
			Call0(g, "lineStyle");
			CallN(g, "beginFill", { c, 1.0 });
			CallN(g, "drawCircle", { cx, cy, 3.0 });
			Call0(g, "endFill");
			if (hidden) {
				CallN(g, "lineStyle", { 2.5, static_cast<double>(kRed), 1.0 });
				CallN(g, "moveTo", { cx - 12, cy + 8 });
				CallN(g, "lineTo", { cx + 12, cy - 8 });
			}
		}

		void WardrobeMenu::DrawStar(Value & clip, bool on)
		{
			// 2.4: the hit area is the clip's ONLY fill. The filled (favourite) star is drawn on a child clip: drawn on the
			// clip itself, its fill overlapped the hit area and the game's Flash player missed clicks on the middle of a
			// filled star (they went to the item row underneath, so unstarring picked the item instead).
			Clear(clip);
			Box(clip, 0, 0, 22, 22, 0x000000, 0.01, 0.0);	// hit area
			Value fill, fillName;
			R()->CreateString(&fillName, "starFill");
			Call1(clip, "getChildByName", fillName, &fill);
			if (!fill.Ok()) {
				fill = Clip(clip, "starFill", 0, 0);
				SetBool(fill, "mouseEnabled", false);
			}
			Clear(fill);
			Value g, gf;
			if (!clip.Get("graphics", &g))
				return;
			const bool solid = on && fill.Get("graphics", &gf);
			const double cx = 11, cy = 11.5;
			CallN(g, "lineStyle", { 1.3, static_cast<double>(on ? kAmber : kDim), 1.0 });
			if (solid)
				CallN(gf, "beginFill", { static_cast<double>(kAmber), 1.0 });
			for (int k = 0; k <= 10; ++k) {
				const double r = (k % 2) ? 4.2 : 9.5;
				const double a = -1.5707963 + k * 3.14159265 / 5.0;
				const double x = cx + r * std::cos(a), y = cy + r * std::sin(a);
				CallN(g, k == 0 ? "moveTo" : "lineTo", { x, y });
				if (solid)
					CallN(gf, k == 0 ? "moveTo" : "lineTo", { x, y });
			}
			if (solid)
				Call0(gf, "endFill");
		}

		// ---------------------------------------------------------------------- views
		void WardrobeMenu::SetView(View v)
		{
			CloseStyle(false);
			if (m_view == View::kPicker && v != View::kPicker)
				ClosePicker(false);
			OpenWho(false);
			EndTyping();
			m_view = v;
			m_rowHover = -1;	// 2.6
			Show(m_rowTip, false);
			m_infoOpen = false;	// 2.8
			Show(m_infoPanel, false);
			m_outHover = -1;	// 2.11
			OpenOther(-1);
			Show(m_rowsView, v == View::kRows);
			Show(m_pickView, v == View::kPicker);
			Show(m_outView, v == View::kOutfits);
			SetNum(m_status, "width", v == View::kRows ? 282.0 : InCloset() ? 222.0 : 340.0);	// HIDE ALL + RESET ALL (+ APPLY) sit beside it
			if (v == View::kRows)
				RefreshRows();
			else if (v == View::kOutfits) {
				m_renameIndex = -1;
				m_deleteConfirm = m_overConfirm = -1;
				RefreshOutfits();
			}
			RefreshTop();
		}

		void WardrobeMenu::RefreshTop()
		{
			const Look l = TargetLook();
			SetLabel("lookToggle", l.enabled ? "外观：开" : "外观：关");
			SetLabel("who", Cut(WhoName(m_target), 18));
			SetLabel("light", kLightNames[static_cast<int>(m_light)]);
			SetLabel("freeze", m_freeze ? "冻结：开" : "冻结：关");
			Highlight("tabRows", m_view == View::kRows || (m_view == View::kPicker && !m_closet));
			Highlight("tabOutfits", m_view == View::kOutfits);
			Highlight("tabCloset", m_view == View::kPicker && m_closet);
			Highlight("who", m_whoOpen || m_target != kPlayerID);
			Highlight("light", m_lightOpen || m_light != LightMode::kOff);
			Highlight("freeze", m_freeze);
		}

		void WardrobeMenu::RefreshRows()
		{
			const Look look = TargetLook();
			m_rows = BuildRows(Target(), look);
			if (!m_allSlots)	// Chinese build: only slots with something worn, shown or hidden (and the weapons row)
				std::erase_if(m_rows, [](const Row & r) { return !r.weapons && !r.shown && !r.real && !r.hidden; });
			SetLabel("allSlots", m_allSlots ? "空槽位：显示" : "空槽位：隐藏");
			const int maxScroll = std::max(0, static_cast<int>(m_rows.size()) - kRowPool);
			m_rowScroll = std::clamp(m_rowScroll, 0, maxScroll);
			for (int i = 0; i < kRowPool; ++i) {
				auto & ui = m_rowUI[i];
				const int idx = m_rowScroll + i;
				if (idx >= static_cast<int>(m_rows.size())) {
					Show(ui.clip, false);
					continue;
				}
				Show(ui.clip, true);
				const Row & r = m_rows[idx];
				const std::string n = std::to_string(i);
				ShowButton("chg" + n, !r.weapons);
				ShowButton("hk" + n, r.weapons && m_target == kPlayerID);	// 2.5: the key works on you
				if (r.weapons) {	// 2.3
					Clear(ui.clip);
					Box(ui.clip, 12, 0, kPW - 24, kRowH - 4, r.hidden ? 0x401010 : 0x303030, r.hidden ? 0.55 : (i % 2 ? 0.0 : 0.35), 0.0);
					if (r.hidden)
						Box(ui.clip, 12, 0, 4, kRowH - 4, kRed, 1.0, 0.0);
					SetStr(R(), ui.group, "text", r.group);
					SetNum(ui.item, "width", 246.0);
					SetStr(R(), ui.item, "text", r.hidden ? "收起时隐藏" : "收起时显示");
					Color(ui.item, r.hidden ? kRed : kText);
					DrawEye(ui.eye, r.hidden);
					if (m_target == kPlayerID) {	// 2.5
						const std::uint32_t hk = HolsterKey();
						SetLabel("hk" + n, m_holsterCapture ? "请按键" : (hk ? ShortKey(KeyComboName(hk)) : "按键 -"));	// 2.9: fits the CHANGE-sized button
						Highlight("hk" + n, hk != 0 || m_holsterCapture);
					}
					ShowButton("sty" + n, false);
					ShowButton("rst" + n, false);
					ShowButton("inf" + n, false);
					continue;
				}
				const bool changed = r.shown != nullptr;
				const bool live = look.enabled;
				// background: plain, or tinted with a coloured bar on the left when changed / hidden
				Clear(ui.clip);
				std::uint32_t bg = 0x303030;
				double bgA = i % 2 ? 0.0 : 0.35;
				if (changed) {
					bg = 0x3A2A08;
					bgA = 0.55;
				} else if (r.hidden) {
					bg = 0x401010;
					bgA = 0.55;
				}
				if (i == m_rowHover) {
					bg = 0xFFFFFF;
					bgA = 0.16;
				}
				Box(ui.clip, 12, 0, kPW - 24, kRowH - 4, bg, bgA, 0.0);
				if (changed || r.hidden)
					Box(ui.clip, 12, 0, 4, kRowH - 4, changed ? kAmber : kRed, live ? 1.0 : 0.4, 0.0);
				SetStr(R(), ui.group, "text", r.group);
				// 2.6: one line - only what is drawn there now (the real item is in the hover box)
				std::string item;
				std::uint32_t itemColor = kText;
				RE::TESObjectARMO * drawn = r.shown ? r.shown : (!r.hidden ? r.real : nullptr);
				const bool styleBtn = drawn && HasStyles(drawn);
				ShowButton("sty" + n, styleBtn);
				ShowButton("inf" + n, true);	// 2.9: fixed at the far right
				SetNum(ui.item, "width", styleBtn ? 170.0 : 224.0);
				if (changed) {
					item = FormName(r.shown);
					if (const std::string st = StyleText(look, r.shown); !st.empty())
						item += " (" + st + ")";
					if (!live)
						itemColor = kFaint;
				} else if (r.hidden) {
					item = "已隐藏";
					itemColor = live ? kRed : kFaint;
				} else if (r.real)
					item = FormName(r.real);
				else {
					item = "（无）";
					itemColor = kDim;
				}
				if (r.extra && itemColor == kText)
					itemColor = kDim;	// 2.7: the item belongs to another area mainly (the hover box says which areas)
				SetStr(R(), ui.item, "text", item);
				Color(ui.item, itemColor);
				DrawEye(ui.eye, r.hidden);
				ShowButton("rst" + n, changed || r.hidden);
			}
			ShowButton("resetAll", !look.Empty());
			std::string s = "共 " + std::to_string(m_rows.size()) + " 行";
			if (maxScroll > 0)
				s += "（滚轮滚动）";
			if (ActorInPowerArmor(Target()))
				s = "动力装甲中：脱下后才显示外观。";
			else
				s += "，指向某行查看详情。";
			Status(s);
			ShowRowTip();
		}

		// 2.8: INFO - everything about one area's row
		void WardrobeMenu::OpenInfo(int row)
		{
			if (row < 0 || row >= static_cast<int>(m_rows.size()) || m_rows[row].weapons) {
				m_infoOpen = false;
				Show(m_infoPanel, false);
				return;
			}
			const Row & r = m_rows[row];
			const Look  look = TargetLook();
			auto describe = [&look](RE::TESObjectARMO * a) {
				char id[16];
				std::snprintf(id, sizeof(id), "%08X", a->GetFormID());
				const std::uint32_t sl = a->bipedModelData.bipedObjectSlots;
				std::string t = FormName(a) + "\n   " + FileName(a) + "   表单 ID " + id + "\n   槽位 " + SlotList(sl) + "   (" + AreaList(sl) + ")";
				if (const std::string st = StyleText(look, a); !st.empty())
					t += "\n   样式：" + st;
				return t;
			};
			std::string t;
			if (r.shown)
				t += "当前显示：  " + describe(r.shown) + "\n\n";
			t += "实际穿着：  " + (r.real ? describe(r.real) : std::string("无")) + "\n\n";
			if (r.shown)
				t += "显示的物品将替代实际物品绘制（仅外观：护甲值和效果不变）。";
			else if (r.hidden)
				t += "此部位已隐藏：不绘制任何内容。";
			else if (r.real)
				t += "未更改：绘制的是实际穿着的物品。";
			else
				t += "此处没有穿着或显示任何物品。";
			if (!look.enabled && (r.shown || r.hidden))
				t += "\n外观当前已关闭（外观：关），因此显示实际装备。";
			SetStr(R(), m_infoTitle, "text", r.group + "   (槽位 " + SlotList(r.mask) + ")");
			SetStr(R(), m_infoText, "text", t);
			m_infoOpen = true;
			Show(m_rowTip, false);
			Show(m_infoPanel, true);
			Status("点击此框或按 Esc 关闭。");
		}

		// 2.6: the hover box under a WEARING row (and the same words in the status line)
		void WardrobeMenu::ShowRowTip()
		{
			const int idx = m_rowScroll + m_rowHover;
			if (m_view != View::kRows || m_styleOpen || m_infoOpen || m_rowHover < 0 || idx >= static_cast<int>(m_rows.size()) || m_rows[idx].weapons) {
				Show(m_rowTip, false);
				return;
			}
			const Row & r = m_rows[idx];
			const Look  look = TargetLook();
			RE::TESObjectARMO * drawn = r.shown ? r.shown : (!r.hidden ? r.real : nullptr);
			std::string title = drawn ? FormName(drawn) : r.hidden ? "已隐藏" : "（无）";
			std::string real;
			if (r.shown)
				real = "实际穿着：" + (r.real ? FormName(r.real) : std::string("无"));
			else if (r.hidden)
				real = r.real ? "实际穿着：" + FormName(r.real) + "（已隐藏）" : "此处未穿戴（保持隐藏）";
			else if (r.real)
				real = "实际穿着（未更改）";
			else
				real = "此处未穿戴";
			if (!look.enabled && (r.shown || r.hidden))
				real += "  -  外观已关闭";
			std::string info = std::string("槽位 ") + SlotList(r.mask);
			if (drawn) {
				const std::string areas = AreaList(drawn->bipedModelData.bipedObjectSlots);
				if (areas.find(',') != std::string::npos)
					info = "覆盖部位：" + areas;	// 2.7: one item over several areas
				const std::string f = FileName(drawn);
				if (!f.empty())
					info += "  -  " + f;
			}
			SetStr(R(), m_tipTitle, "text", Cut(title, 44));
			SetStr(R(), m_tipReal, "text", Cut(real, 48));
			SetStr(R(), m_tipInfo, "text", Cut(info, 56));
			const double rowTop = kContentY + m_rowHover * kRowH;
			double y = rowTop + kRowH - 2;
			if (y + 66 > kStatusY - 2)
				y = rowTop - 66 - 2;
			SetNum(m_rowTip, "y", y);
			Show(m_rowTip, true);
			Status(r.group + ": " + Cut(real, 60) + ".");
		}

		void WardrobeMenu::OpenPicker(int row)
		{
			if (row < 0 || row >= static_cast<int>(m_rows.size()) || m_rows[row].weapons)
				return;
			OpenWho(false);
			const Row & r = m_rows[row];
			m_pickRow = row;
			m_pickMask = r.mask;
			m_pickGroupIdx = r.area;	// 2.7: the row's own area (its mask can hold a bigger item's slots)
			m_pickGroup = r.group;
			m_pickBase = TargetLook();
			m_previewItem = -2;
			m_hover = -1;
			m_resScroll = 0;
			m_closet = false;
			FitItems();
			m_view = View::kPicker;
			Show(m_rowsView, false);
			Show(m_outView, false);
			Show(m_pickView, true);
			OpenMods(false);
			ShowButton("anySlot", true);
			ShowButton("pickBack", true);
			ShowButton("matchMode", false);
			ShowButton("changes", false);	// 2.10: CLOSET only
			ShowButton("closetHide", false);
			ShowButton("closetReset", false);
			ShowButton("closetApply", false);
			RefreshTop();
			SetStr(R(), m_pickTitle, "text", "为以下部位选择：" + m_pickGroup + "  (槽位 " + SlotList(m_pickMask) + ")");
			Filter();
			BeginTyping(m_search);
		}

		// which items fit this body (race); worked out again when the race changes
		void WardrobeMenu::FitItems()
		{
			RE::Actor * a = Target();
			RE::TESRace * race = a ? a->race : nullptr;
			if (!m_fit.empty() && race == m_fitRace)
				return;
			m_fit.clear();
			m_fitRace = race;
			const auto & items = Items();
			m_fit.reserve(items.size());
			for (int i = 0; i < static_cast<int>(items.size()); ++i)
				if (ArmorFitsRace(items[i].armo, race))
					m_fit.push_back(i);
			_MESSAGE("picker: %zu of %zu items fit %s's race", m_fit.size(), items.size(), ActorName(a).c_str());
		}

		// ---- 2.5: CLOSET (the picker with every item; a click asks which area, then the list stays open)
		void WardrobeMenu::OpenCloset()
		{
			CloseStyle(false);
			if (m_view == View::kPicker)
				ClosePicker(false);
			OpenWho(false);
			EndTyping();
			m_closet = true;
			m_pickRow = -1;
			m_pickMask = 0;
			m_pickGroupIdx = kOtherGroup;
			m_pickGroup = "衣柜";
			m_pickBase = TargetLook();
			m_closetApplied = m_pickBase;	// 2.10: the draft starts as the kept look
			m_closetBase = m_pickBase;
			m_previewItem = -2;
			m_hover = -1;
			m_resScroll = 0;
			FitItems();
			m_view = View::kPicker;
			Show(m_rowsView, false);
			Show(m_outView, false);
			Show(m_pickView, true);
			SetNum(m_status, "width", 222.0);	// 2.10: HIDE ALL, RESET ALL, APPLY beside it
			OpenMods(false);
			ShowButton("anySlot", false);
			ShowButton("changes", true);
			ShowButton("closetHide", true);
			ShowButton("closetReset", true);
			ShowButton("closetApply", true);
			ShowButton("pickBack", false);	// 2.6: the MATCH switch sits there instead
			ShowButton("matchMode", true);
			SetLabel("matchMode", ClosetMatch() ? "匹配：开" : "匹配：关");
			Highlight("matchMode", ClosetMatch());
			RefreshTop();
			SetStr(R(), m_pickTitle, "text", ClosetMatch() ? "衣柜：点击穿上 / 脱下" : "衣柜：点击物品，再选部位");
			_MESSAGE("closet: opened for %08X", m_target);
			Filter();
			BeginTyping(m_search);
		}

		void WardrobeMenu::OpenSlots(int item)
		{
			const auto & items = Items();
			if (item < 0 || item >= static_cast<int>(items.size()))
				return;
			EndTyping();
			OpenMods(false);
			m_slotItem = item;
			m_slotOpen = true;
			m_hover = -1;
			// show it now (a quick click can beat the hover preview)
			if (m_previewItem != item) {
				const Look l = WithItem(m_pickBase, 0, items[item].armo);
				PreviewLook(m_target, &l);
				RebuildSoon();
				m_previewItem = item;
			}
			Show(m_slotDrop, true);
			RefreshSlots();
			RefreshPicker();
			Status("点击标有匹配的一行（或按回车）穿上。Esc / 取消：不更改。");
		}

		void WardrobeMenu::CloseSlots(bool picked)
		{
			if (!m_slotOpen)
				return;
			m_slotOpen = false;
			m_slotItem = -1;
			Show(m_slotDrop, false);
			if (!picked)
				m_previewItem = -3;	// PreviewHover puts back the kept look (or the item under the mouse)
			m_hoverSince = GetTickCount64();
			if (m_view == View::kPicker)
				RefreshPicker();
		}

		void WardrobeMenu::RefreshSlots()
		{
			if (!m_slotOpen || m_slotItem < 0)
				return;
			const Item &        it = Items()[m_slotItem];
			const std::uint32_t slots = it.armo->bipedModelData.bipedObjectSlots;
			const int           main = GroupOf(slots);
			const Look &        look = m_pickBase;	// the kept look (the pop-up shows what is there now)
			const auto          worn = WornArmor(Target());
			m_slotGroups.clear();
			for (int g = 0; g < kOtherGroup && static_cast<int>(m_slotGroups.size()) < kSlotPool; ++g)
				if (slots & kGroups[g].slots)
					m_slotGroups.push_back(g);
			if (main == kOtherGroup)
				m_slotGroups.push_back(kOtherGroup);	// slots no named area has (52, 53, 60, 61)
			SetStr(R(), m_slotTitle, "text", "穿上：  " + Cut(it.name, 40));
			for (int i = 0; i < kSlotPool; ++i) {
				auto & ui = m_slotUI[i];
				Clear(ui.clip);
				if (i >= static_cast<int>(m_slotGroups.size())) {
					Show(ui.clip, false);
					continue;
				}
				Show(ui.clip, true);
				const int           g = m_slotGroups[i];
				const std::uint32_t gs = g == kOtherGroup ? slots : kGroups[g].slots;
				const bool          isMain = g == main;
				const bool          covers = (slots & gs) != 0;
				// what is there now
				RE::TESObjectARMO * shown = nullptr;
				for (auto * a : look.show)
					if (a->bipedModelData.bipedObjectSlots & gs) {
						shown = a;
						break;
					}
				RE::TESObjectARMO * real = nullptr;
				for (auto * a : worn)
					if (a->bipedModelData.bipedObjectSlots & gs) {
						real = a;
						break;
					}
				std::string now;
				std::uint32_t nowColor = kDim;
				if (shown)
					now = "显示：" + FormName(shown);
				else if (look.hide & gs) {
					now = "已隐藏" + (real ? "  (实际：" + FormName(real) + ")" : std::string());
					nowColor = kRed;
				} else if (real)
					now = "穿着：" + FormName(real);
				else {
					now = "空";
					nowColor = kFaint;
				}
				if (isMain)
					Box(ui.clip, 0, 0, kPW - 32 - 8, kSlotH - 2, kAccent, 0.28, 0.0);
				else if (covers)
					Box(ui.clip, 0, 0, kPW - 32 - 8, kSlotH - 2, 0x3A2A08, 0.55, 0.0);
				else
					Box(ui.clip, 0, 0, kPW - 32 - 8, kSlotH - 2, 0x303030, i % 2 ? 0.0 : 0.3, 0.0);
				SetStr(R(), ui.area, "text", g == kOtherGroup ? "其他 (" + SlotList(slots) + ")" : std::string(kGroups[g].name));
				Color(ui.area, covers ? kWhite : kFaint);
				SetStr(R(), ui.now, "text", Cut(now, 40));
				Color(ui.now, nowColor);
				SetStr(R(), ui.tag, "text", isMain ? "匹配" : covers ? "同时覆盖" : "");
				Color(ui.tag, kAmber);
			}
		}

		void WardrobeMenu::PutOn(int line)
		{
			if (!m_slotOpen || m_slotItem < 0)
				return;
			const Item &        it = Items()[m_slotItem];
			const std::uint32_t slots = it.armo->bipedModelData.bipedObjectSlots;
			const int           main = GroupOf(slots);
			if (line >= 0) {
				if (line >= static_cast<int>(m_slotGroups.size()))
					return;
				const int g = m_slotGroups[line];
				if (g != kOtherGroup && !(slots & kGroups[g].slots)) {
					Status(std::string("只能放到它自己的部位（匹配：") + kGroups[main].name + "）");
					return;
				}
			}
			const std::string name = it.name;
			_MESSAGE("closet: %s put on %s for %08X", FormLabel(it.armo).c_str(), AreaList(slots).c_str(), m_target);
			SetDraft(WithItem(m_pickBase, 0, it.armo));	// 2.10: the draft only (APPLY keeps it)
			m_previewItem = m_slotItem;	// the draft has it now (no hover preview of taking it off until the mouse moves away)
			CloseSlots(true);
			if (m_changesOnly)
				Filter();
			RefreshTop();
			BeginTyping(m_search);
			Status(Cut(name, 22) + " 已穿上，应用后保留。");
		}

		// ---- 2.10: the CLOSET draft
		namespace
		{
			bool HasItem(const Look & l, RE::TESObjectARMO * a) { return std::find(l.show.begin(), l.show.end(), a) != l.show.end(); }

			bool SameLook(const Look & a, const Look & b)
			{
				if (a.enabled != b.enabled || a.hide != b.hide || a.show.size() != b.show.size())
					return false;
				for (auto * s : a.show) {
					if (!HasItem(b, s))
						return false;
					const auto * x = a.StyleOf(s);
					const auto * y = b.StyleOf(s);
					if ((x == nullptr) != (y == nullptr) || (x && *x != *y))
						return false;
				}
				return true;
			}
		}

		bool WardrobeMenu::ClosetDirty() const { return InCloset() && !SameLook(m_pickBase, m_closetApplied); }

		bool WardrobeMenu::IsNewInDraft(RE::TESObjectARMO * a) const
		{
			return m_pickBase.enabled && HasItem(m_pickBase, a) && !(m_closetApplied.enabled && HasItem(m_closetApplied, a));
		}

		void WardrobeMenu::ShowKept()
		{
			if (InCloset())
				PreviewLook(m_target, &m_pickBase);
			else
				PreviewLook(m_target, nullptr);
		}

		void WardrobeMenu::SetDraft(const Look & l)
		{
			m_pickBase = l;
			if (SameLook(m_pickBase, m_closetApplied) || (m_pickBase.hide == m_closetApplied.hide && m_pickBase.show.size() == m_closetApplied.show.size() &&
															  std::all_of(m_pickBase.show.begin(), m_pickBase.show.end(), [this](RE::TESObjectARMO * a) { return HasItem(m_closetApplied, a); }) &&
															  m_closetApplied.enabled))
				m_pickBase = m_closetApplied;	// back to exactly what is applied (keeps styles and LOOK on/off as they are)
			PreviewLook(m_target, &m_pickBase);
			RebuildSoon();
		}

		// taking an item off: its slots go back to what m_closetBase has there (WEARING, or hidden after HIDE ALL)
		Look WardrobeMenu::TakeOffLook(RE::TESObjectARMO * item) const
		{
			Look                d = m_pickBase;
			const std::uint32_t m = item->bipedModelData.bipedObjectSlots;
			std::erase(d.show, item);
			if (!HasItem(m_closetBase, item))
				d.styles.erase(item);
			for (auto * s : m_closetBase.show) {
				if (!(s->bipedModelData.bipedObjectSlots & m) || HasItem(d, s))
					continue;
				if (s->bipedModelData.bipedObjectSlots & d.ShowMask())
					continue;	// another draft piece is on part of it now: leave that piece
				d.show.push_back(s);
				if (const auto * st = m_closetBase.StyleOf(s))
					d.styles[s] = *st;
			}
			d.hide = (d.hide & ~m) | (m_closetBase.hide & m & ~d.ShowMask());
			d.enabled = true;
			return d;
		}

		std::string WardrobeMenu::BackTo(RE::TESObjectARMO * item) const
		{
			const std::uint32_t m = item->bipedModelData.bipedObjectSlots;
			std::string         out;
			const Look          d = TakeOffLook(item);
			for (auto * s : d.show)
				if ((s->bipedModelData.bipedObjectSlots & m) && !HasItem(m_pickBase, s))
					out += (out.empty() ? "" : ", ") + FormName(s);
			if (out.empty())
				out = (d.hide & m) ? "已隐藏" : "实际装备";
			return out;
		}

		void WardrobeMenu::TakeOff(RE::TESObjectARMO * item)
		{
			const std::string back = BackTo(item);
			_MESSAGE("closet: %s taken off for %08X (back to: %s)", FormLabel(item).c_str(), m_target, back.c_str());
			SetDraft(TakeOffLook(item));
			m_previewItem = -2;
			if (m_changesOnly)
				Filter();
			else
				RefreshPicker();
			Status(Cut(FormName(item), 18) + " 已脱下，恢复为：" + Cut(back, 20) + ".");
		}

		void WardrobeMenu::ApplyCloset()
		{
			if (!InCloset())
				return;
			ForgetHiddenShown(m_target, m_pickBase.ShowMask() | m_pickBase.hide);
			SetLook(m_target, m_pickBase, "closet apply");
			_MESSAGE("closet: APPLY for %08X (%zu shown, hide %08X)", m_target, m_pickBase.show.size(), m_pickBase.hide);
			m_pickBase = TargetLook();
			m_closetApplied = m_pickBase;
			m_closetBase = m_pickBase;
			PreviewLook(m_target, &m_pickBase);
		}

		bool WardrobeMenu::AskLeave(Leave what, std::uint32_t id, const char * why)
		{
			if (!ClosetDirty())
				return false;
			CloseSlots(false);
			OpenMods(false);
			EndTyping();
			m_leave = what;
			m_leaveTarget = id;
			m_leaveWhy = why;
			m_leaveOpen = true;
			int n = 0;
			for (auto * a : m_pickBase.show)
				if (IsNewInDraft(a))
					++n;
			std::string t = n ? std::to_string(n) + " 件新物品" : std::string("隐藏的部位已更改");
			SetStr(R(), m_leaveText, "text", t + "。离开前要保留吗？");
			Show(m_leaveBox, true);
			Status("应用：保留；放弃：丢弃；返回：留下。");
			return true;
		}

		void WardrobeMenu::EndLeave(int choice)
		{
			if (!m_leaveOpen)
				return;
			m_leaveOpen = false;
			Show(m_leaveBox, false);
			const Leave         what = m_leave;
			const std::uint32_t id = m_leaveTarget;
			const char *        why = m_leaveWhy;
			m_leave = Leave::kNone;
			if (choice == 2) {	// BACK
				RefreshPicker();
				BeginTyping(m_search);
				return;
			}
			if (choice == 0)
				ApplyCloset();
			else {
				_MESSAGE("closet: changes discarded for %08X", m_target);
				m_pickBase = m_closetApplied;	// DISCARD
			}
			DoLeave(what, id, why);
		}

		void WardrobeMenu::DoLeave(Leave what, std::uint32_t id, const char * why)
		{
			m_pickBase = m_closetApplied;	// nothing left in the draft (APPLY made them the same)
			switch (what) {
			case Leave::kRows:
				SetView(View::kRows);
				break;
			case Leave::kOutfits:
				SetView(View::kOutfits);
				break;
			case Leave::kTarget:
				SetTarget(id);
				RefreshTop();
				break;
			case Leave::kClose:
				PreviewLook(m_target, nullptr);
				RequestClose(why ? why : "closet");
				break;
			default:
				break;
			}
		}

		void WardrobeMenu::TryClose(const char * why)
		{
			if (AskLeave(Leave::kClose, 0, why))
				return;
			RequestClose(why);
		}

		void WardrobeMenu::ClosePicker(bool keep)
		{
			if (m_slotOpen) {	// 2.5 (the preview is put back below)
				m_slotOpen = false;
				m_slotItem = -1;
				Show(m_slotDrop, false);
			}
			m_closet = false;
			EndTyping();
			if (!keep)
				PreviewLook(m_target, nullptr);	// back to the kept look
			m_pickRow = -1;
			m_hover = -1;
			m_previewItem = -2;
			m_barDrag = false;
			OpenMods(false);
		}

		// an item is listed on the row of its main body area (the first area it covers, top to bottom), so full
		// outfits that also cover arms and legs are under OUTFIT, not under CHEST or ARM. ANY SLOT lists everything.
		bool ItemOnRow(const Item & it, int group, std::uint32_t mask, bool any)
		{
			if (any)
				return true;
			if (group == kOtherGroup)
				return (it.slots & mask) != 0;
			return GroupOf(it.slots) == group;
		}

		void WardrobeMenu::Filter()
		{
			m_results.clear();
			const auto & items = Items();
			if (InCloset() && m_changesOnly) {	// 2.10: only what this draft put on and isn't applied (every plugin, no search)
				for (int i = 0; i < static_cast<int>(items.size()); ++i)
					if (IsNewInDraft(items[i].armo))
						m_results.push_back(i);
				m_resScroll = 0;
				RefreshPicker();
				return;
			}
			for (int i : m_fit) {
				const Item & it = items[i];
				if (!ItemOnRow(it, m_pickGroupIdx, m_pickMask, AnyArea()))
					continue;
				if (m_modFilter >= 0 && it.modIndex != m_modFilter)
					continue;
				if (!m_searchText.empty() && it.lname.find(m_searchText) == std::string::npos)
					continue;
				if (m_favOnly && !IsFavouriteItem(it.armo))
					continue;
				m_results.push_back(i);
			}
			m_resScroll = 0;
			RefreshPicker();
		}

		void WardrobeMenu::RefreshPicker()
		{
			const auto & items = Items();
			const int total = static_cast<int>(m_results.size());
			const int maxScroll = std::max(0, total - kResPool);
			m_resScroll = std::clamp(m_resScroll, 0, maxScroll);
			// 2.6: WORN = drawn on the character now (with the kept look)
			const std::vector<RE::TESObjectARMO *> worn = VisibleItems(Target(), m_pickBase);
			// 2.7: CLOSET with MATCH on - REPLACES = putting it on takes off something drawn now (shared slots)
			const bool markReplace = m_closet && ClosetMatch();
			auto replaced = [&worn](RE::TESObjectARMO * item) {
				std::vector<RE::TESObjectARMO *> out;
				for (auto * v : worn)
					if (v != item && (v->bipedModelData.bipedObjectSlots & item->bipedModelData.bipedObjectSlots))
						out.push_back(v);
				return out;
			};
			for (int i = 0; i < kResPool; ++i) {
				auto & ui = m_resUI[i];
				const int idx = m_resScroll + i;
				Clear(ui.clip);
				if (idx >= total) {
					Show(ui.clip, false);
					Show(m_resStar[i], false);
					continue;
				}
				Show(ui.clip, true);
				const bool hot = i == m_hover;
				Box(ui.clip, 0, 0, kResW, kResH - 2, hot ? 0xFFFFFF : 0x303030, hot ? 0.22 : (i % 2 ? 0.0 : 0.3), 0.0);
				const int v = m_results[idx];
				DrawStar(m_resStar[i], IsFavouriteItem(items[v].armo));
				Show(m_resStar[i], true);
				// 2.3: STYLES = the item has workbench paints / materials (worked out on the main thread, shown when known)
				const bool styles = HasStyles(items[v].armo, true);
				const bool on = std::find(worn.begin(), worn.end(), items[v].armo) != worn.end();
				const bool repl = !on && markReplace && !replaced(items[v].armo).empty();
				const bool isNew = m_closet && IsNewInDraft(items[v].armo);	// 2.10: on in the draft, not applied yet
				// 2.9: fixed columns. 2.12: STYLES is a brush icon; with one plugin picked the plugin column goes and the
				// mark + brush move to the right edge, so the name gets the room
				const bool   onePlugin = m_modFilter >= 0 && !(m_closet && m_changesOnly);
				const bool   mark = on || repl || isNew;
				// 2.13: back to the word STYLES (the brush wasn't clear); columns as 2.9 with PLUGIN: ALL
				const double markX = onePlugin ? 370.0 : 206.0, tagX = onePlugin ? 440.0 : 274.0;
				SetNum(ui.name, "width", mark ? markX - 34.0 : styles ? tagX - 34.0 : (onePlugin ? 460.0 : 298.0));
				SetNum(ui.worn, "x", markX);
				SetNum(ui.worn, "width", 66.0);
				SetNum(ui.tag, "x", tagX);
				SetStr(R(), ui.tag, "text", styles ? "样式" : "");
				Show(ui.brush, false);
				SetStr(R(), ui.worn, "text", isNew ? "新增" : on ? "已穿" : repl ? "替换" : "");
				Color(ui.worn, isNew ? 0x9CE07A : on ? 0x8FD6FF : 0xFF9A3C);
				SetStr(R(), ui.name, "text", items[v].name);
				SetStr(R(), ui.mod, "text", onePlugin ? std::string() : items[v].mod);	// 2.12: no plugin column when one is picked
			}
			// scroll bar
			Clear(m_pickBar);
			const double trackH = kResPool * kResH - 2;
			Box(m_pickBar, 0, 0, 12, trackH, 0xFFFFFF, 0.08, 0.25);
			if (maxScroll > 0) {
				const double thumbH = std::max(24.0, trackH * kResPool / total);
				const double y = (trackH - thumbH) * m_resScroll / maxScroll;
				Box(m_pickBar, 1, y, 10, thumbH, 0xFFFFFF, 0.55, 0.0);
			}
			Show(m_pickBar, maxScroll > 0);
			SetLabel("modFilter", m_modFilter < 0 ? "插件：全部" : Cut(Mods()[m_modFilter], 26));
			SetLabel("anySlot", m_anySlot ? "任意槽位：开" : "任意槽位：关");
			Highlight("anySlot", m_anySlot);
			SetLabel("favOnly", m_favOnly ? "仅看收藏：开" : "仅看收藏：关");
			Highlight("favOnly", m_favOnly);
			SetLabel("changes", m_changesOnly ? "仅看改动：开" : "仅看改动：关");	// 2.10
			Highlight("changes", m_changesOnly);
			Highlight("closetApply", ClosetDirty());
			Highlight("modFilter", m_modOpen || m_modFilter >= 0);
			std::string replText;	// 2.7: what the item under the mouse would take off
			if (markReplace && m_hover >= 0 && m_resScroll + m_hover < total) {
				RE::TESObjectARMO * h = items[m_results[m_resScroll + m_hover]].armo;
				if (std::find(worn.begin(), worn.end(), h) == worn.end())
					for (auto * a : replaced(h))
						replText += (replText.empty() ? "" : ", ") + FormName(a);
			}
			std::string offText;	// 2.10: CLOSET - what a click on a drawn draft item brings back
			if (m_closet && m_hover >= 0 && m_resScroll + m_hover < total) {
				RE::TESObjectARMO * h = items[m_results[m_resScroll + m_hover]].armo;
				if (m_pickBase.enabled && std::find(m_pickBase.show.begin(), m_pickBase.show.end(), h) != m_pickBase.show.end())
					offText = "点击：脱下（恢复为 " + Cut(BackTo(h), 18) + "）";
			}
			std::string styleText;	// 2.12: the brush icon explained on hover
			if (m_hover >= 0 && m_resScroll + m_hover < total && HasStyles(items[m_results[m_resScroll + m_hover]].armo, true))
				styleText = "有样式（涂装、颜色）。";
			if (!m_modOpen && !m_slotOpen && !m_leaveOpen)
				Status(!offText.empty() ? offText
				       : !replText.empty() ? "将替换：" + Cut(replText, m_closet ? 30 : 70)
				       : !styleText.empty() ? styleText
				       : m_closet && m_changesOnly ? (total ? std::to_string(total) + " 件未应用，点击脱下。" : std::string("草稿中没有新内容。"))
				       : total == 0 && m_favOnly ? std::string("这里还没有收藏：点击星标添加。")
				       : std::to_string(total) + (m_closet ? " 件物品。点击：穿上 / 脱下。"
				                                           : " 件物品。指向预览，点击保留，星标收藏。"));
		}

		// ---- plugin dropdown
		void WardrobeMenu::OpenMods(bool open)
		{
			if (open == m_modOpen && !open)
				return;
			m_modOpen = open;
			Show(m_modDrop, open);
			if (open) {
				m_hover = -1;
				m_modText.clear();
				SetStr(R(), m_modSearch, "text", "");
				FilterMods();
				BeginTyping(m_modSearch);
				Status("选择插件。输入文字筛选，Esc 关闭。");
			} else {
				if (m_typing == &m_modSearch)
					EndTyping();
				if (m_view == View::kPicker)
					RefreshPicker();
			}
		}

		void WardrobeMenu::FilterMods()
		{
			// how many items each plugin has for this row (same race / area rules as the list, search text ignored)
			std::vector<int> counts(Mods().size(), 0);
			int all = 0;
			const auto & items = Items();
			for (int i : m_fit)
				if (ItemOnRow(items[i], m_pickGroupIdx, m_pickMask, AnyArea())) {
					++counts[items[i].modIndex];
					++all;
				}
			m_mods.clear();
			if (m_modText.empty())
				m_mods.emplace_back(-1, all);
			for (int i = 0; i < static_cast<int>(counts.size()); ++i)
				if (counts[i] > 0 && (m_modText.empty() || Lower(Mods()[i]).find(m_modText) != std::string::npos))
					m_mods.emplace_back(i, counts[i]);
			m_modScroll = 0;
			RefreshMods();
		}

		void WardrobeMenu::RefreshMods()
		{
			const int maxScroll = std::max(0, static_cast<int>(m_mods.size()) - kModPool);
			m_modScroll = std::clamp(m_modScroll, 0, maxScroll);
			for (int i = 0; i < kModPool; ++i) {
				auto & ui = m_modUI[i];
				const int idx = m_modScroll + i;
				Clear(ui.clip);
				if (idx >= static_cast<int>(m_mods.size())) {
					Show(ui.clip, false);
					continue;
				}
				Show(ui.clip, true);
				const auto [mod, count] = m_mods[idx];
				const bool chosen = mod == m_modFilter;
				Box(ui.clip, 0, 0, kPW - 32 - 8, kResH - 2, chosen ? kAccent : 0x303030, chosen ? 0.25 : (i % 2 ? 0.0 : 0.3), 0.0);
				SetStr(R(), ui.name, "text", mod < 0 ? "全部插件" : Cut(Mods()[mod], 44));
				SetStr(R(), ui.mod, "text", std::to_string(count));
			}
		}

		void WardrobeMenu::RefreshOutfits()
		{
			auto & outs = Outfits();
			const int maxScroll = std::max(0, static_cast<int>(outs.size()) - kOutPool);
			m_outScroll = std::clamp(m_outScroll, 0, maxScroll);
			for (int i = 0; i < kOutPool; ++i) {
				auto & ui = m_outUI[i];
				const int idx = m_outScroll + i;
				if (idx >= static_cast<int>(outs.size())) {
					Show(ui.clip, false);
					continue;
				}
				Show(ui.clip, true);
				const Outfit & o = outs[idx];
				Clear(ui.clip);
				Box(ui.clip, 0, 0, kPW - 24, kOutH - 3, o.favourite ? 0x3A2A08 : 0x303030, o.favourite ? 0.4 : (i % 2 ? 0.0 : 0.35), 0.0);
				DrawStar(ui.star, o.favourite);
				if (i == m_outHover)
					Box(ui.clip, 0, 0, kPW - 24, kOutH - 3, 0xFFFFFF, 0.12, 0.0);	// 2.11: hover tint
				SetStr(R(), ui.name, "text", Cut(o.name, 32));
				SetStr(R(), ui.tag, "text", o.full ? "完整" : "仅改动");
				Color(ui.tag, o.full ? 0x8FD6FF : kAmber);
				SetNum(ui.tag, "x", std::min(286.0, 32.0 + GetNum(ui.name, "textWidth", 200.0) + 10.0));	// right after the name
				const std::string k = std::to_string(i);
				SetLabel("key" + k, idx == m_keyCapture ? "请按键" : (o.key ? ShortKey(KeyComboName(o.key)) : "按键 -"));
				Highlight("key" + k, o.key != 0 || idx == m_keyCapture);
				Highlight("oth" + k, idx == m_otherRow || idx == m_overConfirm || idx == m_deleteConfirm || idx == m_renameIndex);
			}
			// 2.11: the OTHER list follows its outfit (closed when that row scrolls away)
			if (m_otherRow >= 0) {
				const int row = m_otherRow - m_outScroll;
				if (m_otherRow >= static_cast<int>(outs.size()) || row < 0 || row >= kOutPool)
					OpenOther(-1);
				else {
					const double dropH = 3 * (kBtnH + 4) + 6;
					const double top = kOutY + row * kOutH + 6;
					SetNum(m_otherDrop, "x", 12 + 510 - 108);
					SetNum(m_otherDrop, "y", top + kBtnH + dropH + 2 <= kStatusY ? top + kBtnH + 2 : top - dropH - 2);
					SetLabel("odOver", m_otherRow == m_overConfirm ? "确定？" : "覆盖保存");
					Highlight("odOver", m_otherRow == m_overConfirm);
					SetLabel("odRen", m_otherRow == m_renameIndex ? "重命名中" : "重命名");
					SetLabel("odDel", m_otherRow == m_deleteConfirm ? "确定？" : "删除");
					Highlight("odDel", m_otherRow == m_deleteConfirm);
				}
			}
			ShowOutTip();
			SetLabel("outFull", m_renameIndex >= 0 ? "保存名称" : "保存完整外观");
			ShowButton("outChanges", m_renameIndex < 0);
			std::string s;
			if (outs.empty())
				s = "还没有套装。输入名称后保存。";
			else
				s = "共 " + std::to_string(outs.size()) + " 套（所有存档通用）。指向可查看物品。";
			Status(s);
		}

		// 2.11: the box under the outfit the mouse is on: every item, hidden areas, missing items, key
		void WardrobeMenu::ShowOutTip()
		{
			auto &    outs = Outfits();
			const int idx = m_outScroll + m_outHover;
			if (m_view != View::kOutfits || m_outHover < 0 || idx >= static_cast<int>(outs.size()) || m_otherRow >= 0) {
				Show(m_outTip, false);
				return;
			}
			const Outfit & o = outs[idx];
			std::string    t;
			int            lines = 0;
			for (auto * a : o.look.show) {
				if (lines == 14) {
					t += "...还有 " + std::to_string(o.look.show.size() - 14) + " 件\n";
					++lines;
					break;
				}
				std::string line = FormName(a);
				if (const std::string st = StyleText(o.look, a); !st.empty())
					line += "  (" + st + ")";
				t += Cut(line, 48) + "\n";
				++lines;
			}
			if (o.look.show.empty()) {
				t += o.full ? "（无）\n" : "（无物品）\n";
				++lines;
			}
			if (o.full) {
				t += "隐藏你实际穿着的全部装备。\n";
				++lines;
			} else if (o.look.hide) {
				t += "隐藏部位：" + AreaList(o.look.hide) + "\n";
				lines += 2;	// can wrap
			}
			if (!o.missing.empty()) {
				t += std::to_string(o.missing.size()) + " 件物品来自当前未加载的插件。\n";
				++lines;
			}
			if (o.key) {
				t += "按键：" + KeyComboName(o.key) + "\n";
				++lines;
			}
			SetStr(R(), m_outTipTitle, "text", Cut(o.name, 40) + (o.full ? "   完整外观" : "   仅改动"));
			SetStr(R(), m_outTipText, "text", t);
			const double h = 34 + lines * 20 + 6;
			Clear(m_outTip);
			Box(m_outTip, 0, 0, 380, h, 0x0A0A0A, 0.96, 1.0, kAccent);
			const double rowTop = kOutY + m_outHover * kOutH;
			double       y = rowTop + kOutH;
			if (y + h > kStatusY)
				y = std::max(kContentY, rowTop - h - 2);
			SetNum(m_outTip, "y", y);
			Show(m_outTip, true);
		}

		void WardrobeMenu::OpenOther(int idx)
		{
			m_otherRow = idx;
			Show(m_otherDrop, idx >= 0);
			if (idx < 0)
				return;
			Show(m_outTip, false);
		}

		void WardrobeMenu::StartKeyCapture(int idx)
		{
			m_keyCapture = idx;
			m_deleteConfirm = m_overConfirm = -1;
			for (int vk = 0; vk < 256; ++vk)
				m_capWas[vk] = KeyDown(vk);	// keys already down (the mouse button...) don't count
			g_keyCapture = true;
			RefreshOutfits();
			Status("请为 \"" + Cut(Outfits()[idx].name, 24) + "\" 按下一个键（可加 Ctrl / Alt / Shift）。Esc 取消，再点按键则移除。");
		}

		void WardrobeMenu::StopKeyCapture()
		{
			m_keyCapture = -1;
			m_holsterCapture = false;
			g_keyCapture = false;
		}

		// 2.5: KEY on the HOLSTERED WEAPONS row
		void WardrobeMenu::StartHolsterCapture()
		{
			m_keyCapture = -1;
			m_holsterCapture = true;
			for (int vk = 0; vk < 256; ++vk)
				m_capWas[vk] = KeyDown(vk);	// keys already down (the mouse button...) don't count
			g_keyCapture = true;
			RefreshRows();
			Status("请为收起的武器按下一个键（可加 Ctrl / Alt / Shift）。Esc 取消。");
		}

		void WardrobeMenu::AssignHolsterKey(std::uint32_t combo)
		{
			const std::uint32_t vk = combo & 0xFF;
			if ((combo & 0x700) == 0 && (static_cast<int>(vk) == g_set.hotkey || static_cast<int>(vk) == g_set.npcHotkey)) {
				Status(KeyComboName(combo) + " 已用于打开衣橱。请按其他键（或加 Ctrl / Alt / Shift）。Esc 取消。");
				return;	// still waiting
			}
			StopKeyCapture();
			std::string from;
			for (auto & o : Outfits())
				if (o.key == combo) {
					o.key = 0;	// one thing per key: it moves here
					from = o.name;
				}
			SetHolsterKey(combo);
			_MESSAGE("weapons: holstered weapons key %s%s", KeyComboName(combo).c_str(), from.empty() ? "" : (" (taken from \"" + from + "\")").c_str());
			const bool saved = SaveOutfits();
			RefreshRows();
			std::string msg = KeyComboName(combo) + " 现在可在游戏中隐藏 / 显示收起的武器。";
			if (!from.empty())
				msg += "  (原属于 \"" + Cut(from, 20) + "\")";
			else if (combo == kLookToggleCombo)
				msg += "  (Alt+0 不再用于开关外观。)";
			Status(saved ? msg : "无法写入 Outfits.json，详见 WastelandWardrobe.log");
		}

		void WardrobeMenu::AssignKey(std::uint32_t combo)
		{
			if (m_holsterCapture) {	// 2.5
				AssignHolsterKey(combo);
				return;
			}
			auto &    outs = Outfits();
			const int idx = m_keyCapture;
			if (idx < 0 || idx >= static_cast<int>(outs.size())) {
				StopKeyCapture();
				return;
			}
			const std::uint32_t vk = combo & 0xFF;
			if ((combo & 0x700) == 0 && (static_cast<int>(vk) == g_set.hotkey || static_cast<int>(vk) == g_set.npcHotkey)) {
				Status(KeyComboName(combo) + " 已用于打开衣橱。请按其他键（或加 Ctrl / Alt / Shift）。Esc 取消。");
				return;	// still waiting
			}
			StopKeyCapture();
			std::string from;
			for (auto & other : outs)
				if (&other != &outs[idx] && other.key == combo) {
					other.key = 0;	// one outfit per key: it moves here
					from = other.name;
				}
			if (HolsterKey() == combo) {	// 2.5
				SetHolsterKey(0);
				from = "收起的武器";
			}
			outs[idx].key = combo;
			_MESSAGE("outfits: \"%s\" key %s%s", outs[idx].name.c_str(), KeyComboName(combo).c_str(), from.empty() ? "" : (" (taken from \"" + from + "\")").c_str());
			const bool saved = SaveOutfits();
			RefreshOutfits();
			std::string msg = KeyComboName(combo) + " 现在可在游戏中穿上 \"" + Cut(outs[idx].name, 24) + "\"。";
			if (!from.empty())
				msg += "  (原属于 \"" + Cut(from, 20) + "\")";
			else if (combo == kLookToggleCombo)
				msg += "  (Alt+0 不再用于开关外观。)";
			Status(saved ? msg : "无法写入 Outfits.json，详见 WastelandWardrobe.log");
		}

		void WardrobeMenu::SortOutfits()
		{
			std::stable_sort(Outfits().begin(), Outfits().end(), [](const Outfit & a, const Outfit & b) { return a.favourite && !b.favourite; });
		}

		// the current look of the person being dressed as an outfit
		Outfit WardrobeMenu::MakeOutfit(const std::string & n, bool full)
		{
			Outfit o;
			o.name = n;
			o.full = full;
			const Look cur = TargetLook();
			if (full) {
				o.look.show = VisibleItems(Target(), cur);
				o.look.hide = 0;
				o.look.styles = cur.styles;
			} else {
				o.look = cur;
				o.look.enabled = true;
			}
			o.look.DropUnusedStyles();	// 2.0: styles of the shown items go with the outfit
			return o;
		}

		void WardrobeMenu::SaveOutfit(bool full)
		{
			std::string n = Trim(GetStr(m_name, "text"));
			auto & outs = Outfits();
			if (n.empty())
				n = "套装 " + std::to_string(outs.size() + 1);
			Outfit o = MakeOutfit(n, full);
			auto it = std::find_if(outs.begin(), outs.end(), [&](const Outfit & x) { return Lower(x.name) == Lower(n); });
			if (it != outs.end()) {
				o.favourite = it->favourite;
				*it = o;
			} else
				outs.push_back(o);
			SortOutfits();
			_MESSAGE("outfits: \"%s\" saved (%s, %zu items)", n.c_str(), full ? "full look" : "changes", o.look.show.size());
		}

		// ---- WHO dropdown
		// a small drawn arrow at the right of a dropdown button
		void WardrobeMenu::Arrow(const std::string & button)
		{
			auto it = m_buttons.find(button);
			if (it == m_buttons.end())
				return;
			Value a = Clip(it->second, button + "Arrow", m_btnW[button] - 16, 9);
			Value g;
			if (!a.Get("graphics", &g))
				return;
			CallN(g, "beginFill", { static_cast<double>(kWhite), 0.9 });
			CallN(g, "moveTo", { 0, 0 });
			CallN(g, "lineTo", { 9, 0 });
			CallN(g, "lineTo", { 4.5, 6 });
			CallN(g, "lineTo", { 0, 0 });
			Call0(g, "endFill");
		}

		void WardrobeMenu::OpenLight(bool open)
		{
			m_lightOpen = open;
			Show(m_lightDrop, open);
		}

		// ---- help: a sheet over the right side of the screen, opened by ? (top right); a click on it, ? or Esc closes it
		void WardrobeMenu::BuildHelp(int fs)
		{
			static const char * const kHelp[] = {
				"#按键与镜头",
				"= 键：为你打开衣橱，- 键：为所看的人打开。Esc / Tab 关闭。",
				"拖动角色旋转（上下拖动移动视角），滚轮缩放，中键拖动平移。",
				"全身 / 上半身 / 头部（右下角）：快速切换镜头。",
				"#穿着",
				"每行代表一个身体部位及其当前外观，指向某行可查看实际穿着。",
				"更换：在该部位显示任意可穿戴物品，可搜索、选插件、收藏。",
				"样式：工作台涂装与颜色（停留试穿）。所有部件：同时应用到每个部件。",
				"眼睛：隐藏  圆箭头：还原  (i)：详情  全部隐藏 / 全部重置",
				"每个部位都会列出（可滚动）。顶部的外观开关控制整套外观。",
				"收起的武器（最后一行）：眼睛隐藏收起状态的武器；按键：游戏内快捷键。",
				"#衣柜",
				"草稿：点击穿上，再次点击脱下。点应用后才会保留到穿着页。",
				"匹配开：放到自身槽位。关：自己选部位。全部隐藏 / 全部重置：仅作用于草稿。",
				"#套装",
				"保存完整外观：保存你所见的一切；穿上后会隐藏全部实际装备。",
				"仅保存改动：只保存你更改或隐藏的槽位，叠加在实际穿着之上。",
				"穿上：直接穿上。更多：覆盖保存、重命名、删除（先确认）。星标：置顶。",
				"按键：点击后按键（可加 Ctrl / Alt / Shift），游戏内一键穿上；再点则移除。",
				"#列表中的词",	// 2.13: a short legend
				"已穿：当前角色身上可见。新增：在衣柜中穿上但尚未应用。",
				"替换：穿上它会脱掉你当前可见的某件物品。样式：带有涂装选项。",
				"完整：套装会隐藏全部实际装备。仅改动：只改变部分槽位。",
				"#右上角",
				"名字按钮：选择为谁换装。冻结：停止时间。灯光：照亮角色。",
				"编辑外貌：对此人打开 LooksMenu，之后返回（右键拖动旋转，滚轮缩放）。",
				"#须知",
				"外观只是视觉效果，数值取决于你实际穿着的装备。Alt+0：外观开 / 关。",
				"外观按人保存在存档中，套装所有存档通用。动力装甲中：外观稍后显示。",
			};
			const double lh = fs + 4, gap = 4, w = 600, pad = 14;	// 2.5: tighter, so the sheet fits the screen
			double h = pad + fs + 14 + pad;
			for (const char * line : kHelp)
				h += line[0] == '#' ? lh + gap : lh;
			m_helpPanel = Hot(m_root, "helpSheet", kW - 24 - w, 24 + kBtnH + 6);
			Box(m_helpPanel, 0, 0, w, h, 0x0A0A0A, 0.96, 0.9);
			const Value fHead = Format(kAmber, fs - 1, true);
			Text(m_helpPanel, m_fTitle, pad, pad - 4, w - 2 * pad, fs + 14, "帮助");
			double y = pad + fs + 14;
			for (const char * line : kHelp) {
				if (line[0] == '#') {
					y += gap;
					Text(m_helpPanel, fHead, pad, y, w - 2 * pad, lh, line + 1);
				} else
					Text(m_helpPanel, m_fText, pad + 8, y, w - 2 * pad - 8, lh, line);
				y += lh;
			}
			Show(m_helpPanel, false);
		}

		void WardrobeMenu::OpenHelp(bool open)
		{
			m_helpOpen = open;
			Show(m_helpPanel, open);
			Highlight("help", open);
		}

		void WardrobeMenu::OpenWho(bool open)
		{
			if (!open && !m_whoOpen)
				return;
			m_whoOpen = open;
			Show(m_whoDrop, open);
			if (!open)
				return;
			auto * p = RE::PlayerCharacter::GetSingleton();
			m_who.clear();
			m_who.push_back({ PlayerName() + "  (你)", kPlayerID, true });
			std::vector<std::uint32_t> listed{ kPlayerID };
			std::vector<RE::Actor *> comp, nearby;
			for (RE::Actor * a : LoadedActors()) {
				if (!a->Get3D() || a->IsDead(false) || !PlayableRace(a))
					continue;
				if (IsCompanion(a))
					comp.push_back(a);
				else if (p && Dist(a, p) < kNearby && !a->IsInCombat() && !a->GetHostileToActor(p) && !ActorInPowerArmor(a))
					nearby.push_back(a);
			}
			auto byDist = [p](RE::Actor * x, RE::Actor * y) { return Dist(x, p) < Dist(y, p); };
			std::sort(comp.begin(), comp.end(), byDist);
			std::sort(nearby.begin(), nearby.end(), byDist);
			if (nearby.size() > 20)
				nearby.resize(20);
			auto add = [&](const char * header, const std::vector<RE::Actor *> & list) {
				if (list.empty())
					return;
				m_who.push_back({ header, 0, false });
				for (RE::Actor * a : list) {
					m_who.push_back({ ActorName(a), a->GetFormID(), CantDress(a) == nullptr });
					listed.push_back(a->GetFormID());
				}
			};
			add("同伴", comp);
			add("附近", nearby);
			std::vector<WhoLine> dressed;
			for (std::uint32_t id : DressedIDs()) {
				if (std::find(listed.begin(), listed.end(), id) != listed.end())
					continue;
				RE::Actor * a = ActorByID(id);
				if (!a)
					continue;
				const bool loaded = a->Get3D() && CantDress(a) == nullptr;
				dressed.push_back({ ActorName(a), id, loaded });
			}
			if (!dressed.empty()) {
				m_who.push_back({ "已换装", 0, false });
				for (auto & d : dressed)
					m_who.push_back(d);
			}
			m_whoScroll = 0;
			RefreshWho();
			Status("选择为谁换装。灰色：当前不在附近。");
		}

		void WardrobeMenu::RefreshWho()
		{
			const int maxScroll = std::max(0, static_cast<int>(m_who.size()) - kWhoPool);
			m_whoScroll = std::clamp(m_whoScroll, 0, maxScroll);
			for (int i = 0; i < kWhoPool; ++i) {
				auto & ui = m_whoUI[i];
				const int idx = m_whoScroll + i;
				Clear(ui.clip);
				if (idx >= static_cast<int>(m_who.size())) {
					Show(ui.clip, false);
					continue;
				}
				Show(ui.clip, true);
				const WhoLine & w = m_who[idx];
				const bool cur = w.id && w.id == m_target;
				if (w.id)
					Box(ui.clip, 0, 0, kPW - 16 - 140 - 8, kResH - 2, cur ? kAccent : 0x303030, cur ? 0.25 : (i % 2 ? 0.0 : 0.3), 0.0);
				SetStr(R(), ui.name, "text", w.id ? "   " + Cut(w.text, 30) : w.text);
				Color(ui.name, !w.id ? kAccent : w.enabled ? kText : kFaint);
				std::string extra;
				if (w.id && w.id != kPlayerID) {
					const Look l = GetLook(w.id);
					if (!l.Empty())
						extra = "dressed";
				}
				SetStr(R(), ui.mod, "text", extra);
			}
		}

		void WardrobeMenu::SetTarget(std::uint32_t id)
		{
			if (id == m_target)
				return;
			RE::Actor * a = ActorByID(id);
			if (const char * why = CantDress(a)) {
				Status(ActorName(a) + why + "。");
				return;
			}
			const bool closet = m_view == View::kPicker && m_closet;	// 2.5: the CLOSET stays open for the new person
			if (m_view == View::kPicker)
				ClosePicker(false);
			Unpause();
			m_target = id;
			if (id != kPlayerID)
				Pause(id);
			Relight();
			m_yaw = a->GetHeading();
			m_rowScroll = 0;
			_MESSAGE("menu: now dressing %s", FormLabel(a).c_str());
			if (closet)
				OpenCloset();
			else
				SetView(m_view == View::kPicker ? View::kRows : m_view);
		}

		// ---------------------------------------------------------------------- text boxes
		void WardrobeMenu::TextEntry(bool on)
		{
			if (on == m_textEntry)
				return;
			auto * cm = RE::ControlMap::GetSingleton();
			if (!cm)
				return;
			if (on && cm->byTextEntryCount < 127) {
				++cm->byTextEntryCount;
				m_textEntry = true;
			} else if (!on) {
				if (cm->byTextEntryCount > 0)
					--cm->byTextEntryCount;
				m_textEntry = false;
			}
			g_typingInBox = m_textEntry;	// 2.15: other mods' key handlers don't get keys while this is on
		}

		void WardrobeMenu::BeginTyping(Value & tf)
		{
			if (m_typing == &tf)
				return;
			EndTyping();
			SetStr(R(), tf, "type", "input");
			SetBool(tf, "selectable", true);
			SetBool(tf, "mouseEnabled", true);
			TextEntry(true);
			Value stage;
			if (m_root.Get("stage", &stage) && stage.IsObject())
				stage.SetMember("focus", tf);
			const double n = static_cast<double>(Utf16Length(GetStr(tf, "text")));
			CallN(tf, "setSelection", { n, n });
			m_typing = &tf;
		}

		void WardrobeMenu::EndTyping()
		{
			TextEntry(false);
			if (!m_typing)
				return;
			SetStr(R(), *m_typing, "type", "dynamic");
			SetBool(*m_typing, "selectable", false);
			SetBool(*m_typing, "mouseEnabled", false);
			Value stage;
			if (m_root.Get("stage", &stage) && stage.IsObject())
				stage.SetMember("focus", Value(nullptr));
			m_typing = nullptr;
		}

		// ---------------------------------------------------------------------- events
		int Index(const std::string & name, const char * prefix)
		{
			const std::size_t n = std::strlen(prefix);
			if (name.size() <= n || name.compare(0, n, prefix) != 0)
				return -1;
			for (std::size_t i = n; i < name.size(); ++i)
				if (name[i] < '0' || name[i] > '9')
					return -1;
			return std::atoi(name.c_str() + n);
		}

		void WardrobeMenu::OnClick(const std::string & name)
		{
			if (m_closing)
				return;
			int i;
			if (m_leaveOpen) {	// 2.10: the APPLY / DISCARD / BACK box takes every click
				if (name == "leaveApply")
					EndLeave(0);
				else if (name == "leaveDiscard")
					EndLeave(1);
				else if (name == "leaveBack")
					EndLeave(2);
				return;
			}
			if (m_keyCapture >= 0 && Index(name, "key") < 0) {
				StopKeyCapture();	// any other click: no change
				RefreshOutfits();
			}
			if (m_holsterCapture && Index(name, "hk") < 0) {	// 2.5
				StopKeyCapture();
				if (m_view == View::kRows)
					RefreshRows();
			}
			if (name == "close") {
				TryClose("X");	// 2.10: asks first when CLOSET has changes
				return;
			}
			if (m_infoOpen && name != "infoPanel" && Index(name, "inf") < 0) {	// 2.8: a click elsewhere closes INFO
				m_infoOpen = false;
				Show(m_infoPanel, false);
			}
			// ---- 2.5: CLOSET slot pop-up (a click on another item opens it for that item; anything else closes it)
			if (m_slotOpen) {
				if (name == "slotCancel") {
					CloseSlots(false);
					BeginTyping(m_search);
					return;
				}
				if ((i = Index(name, "slot")) >= 0) {
					PutOn(i);
					return;
				}
				if (Index(name, "res") < 0 && Index(name, "rfav") < 0)
					CloseSlots(false);
			}
			// ---- STYLE dropdown (2.0)
			if ((i = Index(name, "sl")) >= 0 && m_styleOpen) {
				PickStyle(m_styleScroll + i);
				return;
			}
			if ((i = Index(name, "sty")) >= 0) {
				const int row = m_rowScroll + i;
				if (m_styleOpen && m_styleRow == row)
					CloseStyle(false);
				else
					OpenStyle(row);
				return;
			}
			if (name == "styleAll" && m_styleOpen) {	// 2.6
				s_styleAll = !s_styleAll;
				m_stylePreview = -3;	// try the line under the mouse again, with or without the other pieces
				m_styleHoverSince = GetTickCount64();
				RefreshStyle();
				Status(s_styleAll ? "所有部件开：同时应用到其他有该样式的部件" : "所有部件关：仅应用到这一件");
				return;
			}
			if (m_styleOpen)
				CloseStyle(false);
			// ---- WHO dropdown
			if (name == "who") {
				OpenWho(!m_whoOpen);
				if (!m_whoOpen)
					SetView(m_view);
				RefreshTop();
				return;
			}
			if ((i = Index(name, "who")) >= 0 && m_whoOpen) {
				const int idx = m_whoScroll + i;
				if (idx < static_cast<int>(m_who.size()) && m_who[idx].id) {
					const WhoLine w = m_who[idx];
					OpenWho(false);
					if (!w.enabled && w.id != kPlayerID) {
						Status(w.text + "不在附近（或现在无法换装）。");
						return;
					}
					if (!AskLeave(Leave::kTarget, w.id)) {	// 2.10
						SetTarget(w.id);
						RefreshTop();
					}
				}
				return;
			}
			if (m_whoOpen)
				OpenWho(false);
			if (m_lightOpen && name != "light" && Index(name, "lt") < 0) {
				OpenLight(false);
				RefreshTop();
			}
			if (name == "help" || name == "helpSheet") {
				OpenHelp(name == "help" && !m_helpOpen);
				return;
			}
			if (m_helpOpen)
				OpenHelp(false);
			if (name == "lookToggle") {
				Look l = TargetLook();
				l.enabled = !l.enabled;
				SetLook(m_target, l, l.enabled ? "switched on" : "switched off");
				if (InCloset()) {	// 2.10: the draft follows LOOK on / off
					m_closetApplied.enabled = m_closetBase.enabled = m_pickBase.enabled = l.enabled;
					ShowKept();
					RefreshPicker();
				}
				RefreshTop();
				if (m_view == View::kRows)
					RefreshRows();
				return;
			}
			if (name == "tabRows") {
				if (!AskLeave(Leave::kRows))	// 2.10
					SetView(View::kRows);
				return;
			}
			if (name == "tabOutfits") {
				if (!AskLeave(Leave::kOutfits))	// 2.10
					SetView(View::kOutfits);
				return;
			}
			if (name == "tabCloset") {	// 2.5
				if (!InCloset())	// 2.10: a second click keeps the draft
					OpenCloset();
				return;
			}
			if (name == "camFull" || name == "camUpper" || name == "camHead") {
				Preset(name == "camFull" ? 0 : name == "camUpper" ? 1 : 2);
				return;
			}
			if (name == "light") {
				OpenLight(!m_lightOpen);
				RefreshTop();
				return;
			}
			if ((i = Index(name, "lt")) >= 0 && m_lightOpen) {
				OpenLight(false);
				SetLight(static_cast<LightMode>(std::clamp(i, 0, 3)));
				RefreshTop();
				return;
			}
			if (name == "editLooks") {
				RE::Actor * a = Target();
				if (ClosetDirty()) {	// 2.10
					Status("请先点应用或全部重置。");
					return;
				}
				if (!LooksMenuInstalled()) {
					Status("未安装 LooksMenu。");
					return;
				}
				if (const char * why = (m_target == kPlayerID ? nullptr : CantDress(a))) {
					Status(ActorName(a) + why + "。");
					return;
				}
				const std::uint32_t id = m_target;
				_MESSAGE("menu: EDIT LOOKS for %s", FormLabel(a).c_str());
				m_paused = 0;	// an NPC stays held still while LooksMenu is open (released when it's all done)
				m_keepCam = !OrbitCameraInstalled();	// with Orbit Camera installed, it drives LooksMenu's camera
				RequestClose("edit looks");
				BeginLooks(id);	// LooksMenu is asked once the wardrobe and its camera are gone (WatchLooks)
				return;
			}
			if (name == "freeze") {
				m_freeze = !m_freeze;
				s_freeze = m_freeze;
				RefreshTop();
				return;
			}
			// ---- rows
			if (name == "infoPanel") {	// 2.8
				OpenInfo(-1);
				RefreshRows();
				return;
			}
			if ((i = Index(name, "inf")) >= 0 && m_view == View::kRows) {
				const int row = m_rowScroll + i;
				CloseStyle(false);
				if (m_infoOpen)
					OpenInfo(-1);
				else
					OpenInfo(row);
				return;
			}
			if (name == "hideAll") {	// 2.8: every area hidden (a bare body to dress from)
				ForgetHiddenShown(m_target, 0);
				Look l;
				l.hide = kFullHide;
				l.enabled = true;
				SetLook(m_target, l, "hide all");
				RefreshRows();
				RefreshTop();
				Status("已全部隐藏。全部重置可恢复实际装备。");
				return;
			}
			if (name == "resetAll") {
				ForgetHiddenShown(m_target, 0);
				SetLook(m_target, Look(), "reset all");	// empty look = back to the real gear everywhere
				RefreshRows();
				RefreshTop();
				Status("已恢复为实际外观。");
				return;
			}
			if (name == "allSlots") {
				m_allSlots = !m_allSlots;
				s_allSlots = m_allSlots;
				RefreshRows();
				return;
			}
			if ((i = Index(name, "chg")) >= 0) {
				OpenPicker(m_rowScroll + i);
				return;
			}
			if ((i = Index(name, "hk")) >= 0) {	// 2.5: KEY on the HOLSTERED WEAPONS row; a second click removes the key
				if (m_holsterCapture) {
					StopKeyCapture();
					if (const std::uint32_t hk = HolsterKey()) {
						SetHolsterKey(0);
						const bool saved = SaveOutfits();
						RefreshRows();
						Status(saved ? KeyComboName(hk) + " 不再用于隐藏收起的武器。" : "无法写入 Outfits.json，详见 WastelandWardrobe.log");
					} else {
						RefreshRows();
						Status("收起的武器未设置按键。");
					}
					return;
				}
				StartHolsterCapture();
				return;
			}
			if ((i = Index(name, "eye")) >= 0 && m_rowScroll + i < static_cast<int>(m_rows.size()) && m_rows[m_rowScroll + i].weapons) {
				const bool hide = !HolsterHidden(m_target);	// 2.3
				SetHolsterHidden(m_target, hide);
				RefreshRows();
				Status(hide ? "已隐藏收起的武器，手持武器仍会显示。" : "已重新显示收起的武器。");
				return;
			}
			if ((i = Index(name, "eye")) >= 0 && m_rowScroll + i < static_cast<int>(m_rows.size())) {
				const Row r = m_rows[m_rowScroll + i];
				Look l = TargetLook();
				if (r.hidden) {
					l.hide &= ~r.mask;
					// bring back what was shown here before it was hidden
					auto it = s_hiddenShown.find(m_target);
					if (it != s_hiddenShown.end())
						for (auto * a : it->second)
							if (a->bipedModelData.bipedObjectSlots & r.mask)
								l = WithItem(l, 0, a);
					ForgetHiddenShown(m_target, r.mask);
					SetLook(m_target, l, "show");
				} else {
					ForgetHiddenShown(m_target, r.mask);
					auto & kept = s_hiddenShown[m_target];
					for (auto * a : l.show)
						if (a->bipedModelData.bipedObjectSlots & r.mask)
							kept.push_back(a);
					if (kept.empty())
						s_hiddenShown.erase(m_target);
					SetLook(m_target, WithHidden(l, r.mask), "hide");
				}
				RefreshRows();
				RefreshTop();
				return;
			}
			if ((i = Index(name, "rst")) >= 0 && m_rowScroll + i < static_cast<int>(m_rows.size()) && !m_rows[m_rowScroll + i].weapons) {
				const Row & r = m_rows[m_rowScroll + i];
				ForgetHiddenShown(m_target, r.mask);
				SetLook(m_target, WithReset(TargetLook(), r.mask), "reset");
				RefreshRows();
				return;
			}
			// ---- picker
			if (name == "pickBack") {
				SetView(View::kRows);
				return;
			}
			if (name == "matchMode") {	// 2.6
				SetClosetMatch(!ClosetMatch());
				SaveOutfits();
				SetLabel("matchMode", ClosetMatch() ? "匹配：开" : "匹配：关");
				Highlight("matchMode", ClosetMatch());
				SetStr(R(), m_pickTitle, "text", ClosetMatch() ? "衣柜：点击穿上 / 脱下" : "衣柜：点击物品，再选部位");
				Status(ClosetMatch() ? "匹配开：点击将物品穿到它自己的槽位。" : "匹配关：点击后选择穿到哪个部位。");
				return;
			}
			if (name == "searchBox") {
				OpenMods(false);
				BeginTyping(m_search);
				return;
			}
			if (name == "searchClear") {
				SetStr(R(), m_search, "text", "");
				m_searchText.clear();
				OpenMods(false);
				Filter();
				BeginTyping(m_search);
				return;
			}
			if (name == "modFilter") {
				OpenMods(!m_modOpen);
				if (!m_modOpen)
					BeginTyping(m_search);
				return;
			}
			if (name == "modClose") {
				OpenMods(false);
				BeginTyping(m_search);
				return;
			}
			if (name == "modBox") {
				BeginTyping(m_modSearch);
				return;
			}
			if ((i = Index(name, "mod")) >= 0 && m_modOpen) {
				const int idx = m_modScroll + i;
				if (idx < static_cast<int>(m_mods.size())) {
					m_modFilter = m_mods[idx].first;
					OpenMods(false);
					Filter();
					BeginTyping(m_search);
				}
				return;
			}
			if (name == "anySlot") {
				m_anySlot = !m_anySlot;
				Filter();
				return;
			}
			if (name == "favOnly") {
				m_favOnly = !m_favOnly;
				Filter();
				return;
			}
			if (name == "changes" && InCloset()) {	// 2.10
				m_changesOnly = !m_changesOnly;
				Filter();
				return;
			}
			if (name == "closetHide" && InCloset()) {	// 2.10: every area hidden, in the draft only
				Look l;
				l.hide = kFullHide;
				l.enabled = true;
				l.styles = m_pickBase.styles;
				m_closetBase = l;	// taking an item off now goes back to hidden
				SetDraft(l);
				m_previewItem = -2;
				if (m_changesOnly)
					Filter();
				else
					RefreshPicker();
				Status("已全部隐藏（尚未应用）。");
				return;
			}
			if (name == "closetReset" && InCloset()) {	// 2.10: the draft back to WEARING
				m_closetBase = m_closetApplied;
				SetDraft(m_closetApplied);
				m_previewItem = -2;
				if (m_changesOnly)
					Filter();
				else
					RefreshPicker();
				Status("已恢复为穿着页的内容。");
				return;
			}
			if (name == "closetApply" && InCloset()) {	// 2.10
				const bool had = ClosetDirty();
				ApplyCloset();
				if (m_changesOnly)
					Filter();
				else
					RefreshPicker();
				RefreshTop();
				Status(had ? "已应用：穿着页已包含这些改动。" : "没有可应用的新内容。");
				return;
			}
			if ((i = Index(name, "rfav")) >= 0 && !m_modOpen && m_resScroll + i < static_cast<int>(m_results.size())) {
				RE::TESObjectARMO * a = Items()[m_results[m_resScroll + i]].armo;
				SetFavouriteItem(a, !IsFavouriteItem(a));
				if (m_favOnly)
					Filter();
				else
					RefreshPicker();
				return;
			}
			if ((i = Index(name, "res")) >= 0 && !m_modOpen && m_resScroll + i < static_cast<int>(m_results.size())) {
				// 2.4: a click that lands on the star's spot (left end of the row) is a star click, never a pick
				if (i < kResPool && GetNum(m_resUI[i].clip, "mouseX", 100.0) < 28.0) {
					_MESSAGE("picker: click on the star spot of row %d went to the row: treated as a star click", i);
					OnClick("rfav" + std::to_string(i));
					return;
				}
				if (m_closet) {
					const int           itemIdx = m_results[m_resScroll + i];
					RE::TESObjectARMO * a = Items()[itemIdx].armo;
					if (m_pickBase.enabled && HasItem(m_pickBase, a)) {	// 2.10: on in the draft: a click takes it off
						CloseSlots(true);
						TakeOff(a);
						m_previewItem = itemIdx;	// no hover preview putting it back on until the mouse moves away
						return;
					}
					if (ClosetMatch()) {	// 2.6: MATCH on - straight onto its own slots
						m_slotItem = m_results[m_resScroll + i];
						m_slotOpen = true;	// (PutOn works on the pop-up's item; the pop-up is never shown)
						PutOn(-1);
					} else
						OpenSlots(m_results[m_resScroll + i]);	// 2.5: ask which area
					return;
				}
				const Item & it = Items()[m_results[m_resScroll + i]];
				_MESSAGE("picker: %s kept for %s on %08X", FormLabel(it.armo).c_str(), m_pickGroup.c_str(), m_target);
				ForgetHiddenShown(m_target, m_pickMask | it.armo->bipedModelData.bipedObjectSlots);
				SetLook(m_target, WithItem(m_pickBase, m_pickMask, it.armo), "change");
				ClosePicker(true);
				m_view = View::kOutfits;	// so SetView doesn't revert the preview
				SetView(View::kRows);
				return;
			}
			// ---- outfits
			if (name == "nameBox") {
				BeginTyping(m_name);
				return;
			}
			if (name == "outFull" || name == "outChanges") {
				auto & outs = Outfits();
				if (m_renameIndex >= 0 && m_renameIndex < static_cast<int>(outs.size())) {
					const std::string n = Trim(GetStr(m_name, "text"));
					if (!n.empty())
						outs[m_renameIndex].name = n;
					m_renameIndex = -1;
				} else {
					// a name that already exists: ask first (second click saves over it)
					const std::string n = Lower(Trim(GetStr(m_name, "text")));
					int clash = -1;
					for (int k = 0; !n.empty() && k < static_cast<int>(outs.size()); ++k)
						if (Lower(outs[k].name) == n)
							clash = k;
					if (clash >= 0 && m_overConfirm != clash) {
						m_deleteConfirm = -1;
						m_overConfirm = clash;
						m_outScroll = std::clamp(clash, 0, std::max(0, static_cast<int>(outs.size()) - kOutPool));
						RefreshOutfits();
						Status("\"" + outs[clash].name + "\" 已存在。再点一次保存即可覆盖。");
						return;
					}
					m_overConfirm = -1;
					SaveOutfit(name == "outFull");
				}
				EndTyping();
				SetStr(R(), m_name, "text", "");
				const bool saved = SaveOutfits();
				RefreshOutfits();
				if (!saved)
					Status("无法写入 Outfits.json，详见 WastelandWardrobe.log");
				return;
			}
			// 2.11: OTHER list (SAVE OVER / RENAME / DELETE) - the clicks go on to the old per-row handlers
			if ((i = Index(name, "oth")) >= 0 && m_outScroll + i < static_cast<int>(Outfits().size())) {
				const int idx = m_outScroll + i;
				if (m_otherRow == idx)
					OpenOther(-1);
				else {
					m_overConfirm = m_deleteConfirm = -1;
					OpenOther(idx);
				}
				RefreshOutfits();
				return;
			}
			if ((name == "odOver" || name == "odRen" || name == "odDel") && m_otherRow >= 0) {
				const int         row = m_otherRow - m_outScroll;
				const std::string k = std::to_string(row);
				if (name == "odRen")
					OpenOther(-1);	// typing the new name happens in the NAME box
				OnClick((name == "odOver" ? "over" : name == "odRen" ? "ren" : "del") + k);
				if (name != "odRen" && m_overConfirm < 0 && m_deleteConfirm < 0)
					OpenOther(-1);	// done (a first click leaves SURE? showing in the open list)
				RefreshOutfits();
				return;
			}
			if (m_otherRow >= 0 && name != "otherDrop" && Index(name, "over") < 0 && Index(name, "ren") < 0 && Index(name, "del") < 0) {	// any other click closes the list (and drops a SURE?); over/ren/del come from the list itself
				OpenOther(-1);
				m_overConfirm = m_deleteConfirm = -1;
				if (m_view == View::kOutfits)
					RefreshOutfits();
			}
			if ((i = Index(name, "fav")) >= 0 && m_outScroll + i < static_cast<int>(Outfits().size())) {
				auto & o = Outfits()[m_outScroll + i];
				o.favourite = !o.favourite;
				SortOutfits();
				m_deleteConfirm = m_overConfirm = -1;
				m_renameIndex = -1;
				SaveOutfits();
				RefreshOutfits();
				return;
			}
			if ((i = Index(name, "key")) >= 0 && m_outScroll + i < static_cast<int>(Outfits().size())) {
				// 2.0: click, then press the key (with Ctrl / Alt / Shift if wanted). Esc cancels; a second click removes the key.
				const int idx = m_outScroll + i;
				auto &    o = Outfits()[idx];
				if (m_keyCapture == idx) {
					StopKeyCapture();
					if (o.key) {
						const std::string was = KeyComboName(o.key);
						o.key = 0;
						const bool saved = SaveOutfits();
						RefreshOutfits();
						Status(saved ? was + " 已从 \"" + Cut(o.name, 24) + "\" 移除。" : "无法写入 Outfits.json，详见 WastelandWardrobe.log");
					} else {
						RefreshOutfits();
						Status("没有为 \"" + Cut(o.name, 24) + "\" 设置按键。");
					}
					return;
				}
				StartKeyCapture(idx);
				return;
			}
			if ((i = Index(name, "wear")) >= 0 && m_outScroll + i < static_cast<int>(Outfits().size())) {
				const Outfit & o = Outfits()[m_outScroll + i];
				Look l = o.look;
				l.enabled = true;
				if (o.full)
					l.hide = kFullHide;	// the exact look: no real gear shows
				ForgetHiddenShown(m_target, 0);
				SetLook(m_target, l, ("outfit " + o.name).c_str());
				Status("已穿上 " + o.name + "。");	// stays on OUTFITS, so you can try the next one
				return;
			}
			if ((i = Index(name, "ren")) >= 0 && m_outScroll + i < static_cast<int>(Outfits().size())) {
				m_renameIndex = m_outScroll + i;
				m_deleteConfirm = m_overConfirm = -1;
				SetStr(R(), m_name, "text", Outfits()[m_renameIndex].name);
				BeginTyping(m_name);
				RefreshOutfits();
				Status("输入新名称，然后按回车或点保存名称。");
				return;
			}
			if ((i = Index(name, "over")) >= 0 && m_outScroll + i < static_cast<int>(Outfits().size())) {
				const int idx = m_outScroll + i;
				auto & outs = Outfits();
				if (m_overConfirm != idx) {
					m_overConfirm = idx;
					m_deleteConfirm = -1;
					RefreshOutfits();
					Status("用当前外观覆盖 \"" + Cut(outs[idx].name, 24) + "\"？再点一次确定即可。");
					return;
				}
				Outfit o = MakeOutfit(outs[idx].name, outs[idx].full);	// keeps its name, type and star
				o.favourite = outs[idx].favourite;
				const std::string n = o.name;
				outs[idx] = o;
				m_overConfirm = -1;
				m_renameIndex = -1;
				_MESSAGE("outfits: \"%s\" saved over (%s, %zu items)", n.c_str(), o.full ? "full look" : "changes", o.look.show.size());
				const bool saved = SaveOutfits();
				RefreshOutfits();
				Status(saved ? "已覆盖保存 \"" + Cut(n, 30) + "\"。" : "无法写入 Outfits.json，详见 WastelandWardrobe.log");
				return;
			}
			if ((i = Index(name, "del")) >= 0 && m_outScroll + i < static_cast<int>(Outfits().size())) {
				const int idx = m_outScroll + i;
				if (m_deleteConfirm != idx) {
					m_overConfirm = -1;
					m_deleteConfirm = idx;
					RefreshOutfits();
					return;
				}
				Outfits().erase(Outfits().begin() + idx);
				m_deleteConfirm = m_overConfirm = -1;
				m_renameIndex = -1;
				SaveOutfits();
				RefreshOutfits();
				return;
			}
		}

		void WardrobeMenu::OnOver(const std::string & name, bool over)
		{
			if (const int oi = Index(name, "out"); oi >= 0) {	// 2.11: OUTFITS row hover box
				const int before = m_outHover;
				if (over)
					m_outHover = oi;
				else if (m_outHover == oi)
					m_outHover = -1;
				if (m_outHover != before && m_view == View::kOutfits)
					RefreshOutfits();
				return;
			}
			if (const int ri = Index(name, "row"); ri >= 0) {	// 2.6: WEARING row hover box
				const int before = m_rowHover;
				if (over)
					m_rowHover = ri;
				else if (m_rowHover == ri)
					m_rowHover = -1;
				if (m_rowHover != before && m_view == View::kRows) {
					RefreshRows();	// the hover tint (and the box)
				}
				return;
			}
			if (const int si = Index(name, "sl"); si >= 0) {
				if (!m_styleOpen)
					return;
				const int before = m_styleHover;
				if (over)
					m_styleHover = si;
				else if (m_styleHover == si)
					m_styleHover = -1;
				if (m_styleHover != before) {
					m_styleHoverSince = GetTickCount64();
					RefreshStyle();
				}
				return;
			}
			const int i = Index(name, "res");
			if (i < 0 || m_view != View::kPicker || m_modOpen || m_slotOpen)
				return;
			const int before = m_hover;
			if (over)
				m_hover = i;
			else if (m_hover == i)
				m_hover = -1;
			if (m_hover != before) {
				m_hoverSince = GetTickCount64();
				RefreshPicker();
			}
		}

		void WardrobeMenu::OnWheel(const std::string & name, double delta)
		{
			const int step = delta > 0 ? -1 : 1;
			if (name == "stage") {
				m_dist = std::clamp(m_dist * (delta > 0 ? 0.88F : 1.0F / 0.88F), 35.0F, 450.0F);
				return;
			}
			if (m_whoOpen) {
				m_whoScroll += step;
				RefreshWho();
				return;
			}
			if (m_styleOpen) {
				m_styleScroll += step;
				m_styleHover = -1;
				RefreshStyle();
				return;
			}
			if (m_view == View::kRows) {
				m_rowScroll += step;
				m_rowHover = -1;	// 2.6: the rows move under the mouse
				if (m_infoOpen)
					OpenInfo(-1);
				RefreshRows();
			} else if (m_view == View::kPicker) {
				if (m_slotOpen)
					return;	// 2.5: the slot pop-up has no scrolling
				if (m_modOpen) {
					m_modScroll += step * 2;
					RefreshMods();
					return;
				}
				m_resScroll += step * 3;
				m_hover = -1;
				RefreshPicker();
			} else if (m_view == View::kOutfits) {
				m_outScroll += step;
				RefreshOutfits();
			}
		}

		void WardrobeMenu::OnDown(const std::string & name)
		{
			if (name == "stage") {
				m_dragging = true;
				m_dragX = GetNum(m_root, "mouseX");
				m_dragY = GetNum(m_root, "mouseY");
				if (m_typing)
					EndTyping();
				if (m_whoOpen)
					OpenWho(false);
				CloseStyle(false);
				if (m_lightOpen) {
					OpenLight(false);
					RefreshTop();
				}
				return;
			}
			if (name == "pickBar") {
				m_barDrag = true;
				return;
			}
			// a press on the panel outside the text box being typed in ends typing
			if (m_typing && name == "panel") {
				const double mx = GetNum(*m_typing, "mouseX", -1), my = GetNum(*m_typing, "mouseY", -1);
				const double w = GetNum(*m_typing, "width"), h = GetNum(*m_typing, "height");
				if (mx < 0 || my < 0 || mx > w || my > h)
					EndTyping();
			}
		}

		void WardrobeMenu::OnTextChange(const std::string & name)
		{
			if (name == "search") {
				m_searchText = Lower(Trim(GetStr(m_search, "text")));
				m_hover = -1;
				Filter();
			} else if (name == "modSearch") {
				m_modText = Lower(Trim(GetStr(m_modSearch, "text")));
				FilterMods();
			}
		}

		// hover preview: the item under the mouse is drawn on the character after a short rest
		void WardrobeMenu::PreviewHover()
		{
			if (m_view != View::kPicker || m_modOpen || m_slotOpen)
				return;
			if (GetTickCount64() - m_hoverSince < static_cast<ULONGLONG>(g_set.hoverDelayMs))
				return;
			int want = -1;
			if (m_hover >= 0 && m_resScroll + m_hover < static_cast<int>(m_results.size()))
				want = m_results[m_resScroll + m_hover];
			if (want == m_previewItem || (want < 0 && m_previewItem == -2))
				return;
			m_previewItem = want;
			if (want < 0)
				ShowKept();	// 2.2: back to the kept look (2.10: or the CLOSET draft)
			else if (InCloset() && m_pickBase.enabled &&
					 std::find(m_pickBase.show.begin(), m_pickBase.show.end(), Items()[want].armo) != m_pickBase.show.end()) {
				const Look l = TakeOffLook(Items()[want].armo);	// 2.10: a click takes it off - show that
				PreviewLook(m_target, &l);
			} else {
				const Look l = WithItem(m_pickBase, m_pickMask, Items()[want].armo);
				PreviewLook(m_target, &l);
			}
			RebuildSoon();	// 2.3: the mouse already rested; no second wait before the redraw
		}

		// ---------------------------------------------------------------------- stage
		void WardrobeMenu::Pause(std::uint32_t id)
		{
			RE::Actor * a = ActorByID(id);
			if (!a || id == kPlayerID)
				return;
			if (g_heldNPC.load() == id) {	// still held from EDIT LOOKS: ours again
				m_paused = id;
				return;
			}
			// only an NPC that is up and about (a quest may already hold it still)
			if (static_cast<const RE::ActorState &>(*a).lifeState != 0)
				return;
			m_paused = id;
			g_heldNPC = id;
			RunTask([id]() {
				if (RE::Actor * x = ActorByID(id))
					RunConsole("SetRestrained 1", x);
			});
		}

		void WardrobeMenu::Unpause()
		{
			const std::uint32_t id = m_paused;
			m_paused = 0;
			if (!id)
				return;
			// not after a load (the old game's NPC) and not if EDIT LOOKS took them over
			std::uint32_t want = id;
			if (g_heldNPC.compare_exchange_strong(want, 0))
				SetRestrainedLater(id, false);
		}

		// a new person to dress: the light is placed again next to them (it can't be moved far from where it was placed)
		void WardrobeMenu::Relight()
		{
			if (m_light == LightMode::kOff)
				return;
			const std::uint32_t id = m_target;
			m_lightAt = {};
			RunTask([]() { LightRemove(); });
			RunTask([id]() { LightPlace(id); });
		}

		void WardrobeMenu::SetLight(LightMode m)
		{
			const bool was = m_light != LightMode::kOff;
			m_light = m;
			s_light = m;
			const bool now = m != LightMode::kOff;
			m_lightAt = {};
			if (now && !was) {
				const std::uint32_t id = m_target;
				RunTask([id]() { LightPlace(id); });
			} else if (!now && was)
				RunTask([]() { LightRemove(); });
		}

		void WardrobeMenu::BeginStage()
		{
			if (m_staged)
				return;
			m_staged = true;
			m_closing = false;
			m_escWas = m_tabWas = m_enterWas = true;	// the key that opened the menu is still down
			if (auto * pc = RE::PlayerControls::GetSingleton()) {
				m_inputWasBlocked = pc->blockPlayerInput;
				pc->blockPlayerInput = true;
				m_inputBlocked = true;
			}
			if (g_set.hideHUD)
				if (auto * ui = RE::UI::GetSingleton())
					if (auto hud = ui->GetMenu("HUDMenu")) {
						m_hudWasVisible = hud->menuCanBeVisible;
						hud->menuCanBeVisible = false;
						hud->OnMenuDisplayStateChanged();
						m_hudHidden = true;
					}
			if (m_target != kPlayerID && CantDress(Target()))
				m_target = kPlayerID;
			if (const std::uint32_t held = g_heldNPC.load(); held && held != m_target)
				ReleaseHeld();	// held for EDIT LOOKS, but we're not dressing them now
			if (m_target != kPlayerID)
				Pause(m_target);
			auto * cam = RE::PlayerCamera::GetSingleton();
			RE::Actor * t = Target();
			if (g_set.camera && cam && t && g_looksCam.active && cam->QCameraEquals(RE::CameraStates::kFree)) {
				// back from EDIT LOOKS: the camera is still ours
				m_savedFOV = g_looksCam.fov;
				m_wasFirstPerson = g_looksCam.backToFirst;
				m_weEnteredFree = g_looksCam.leaveFree;
				m_yaw = g_looksCam.yaw;
				m_dist = g_looksCam.dist;
				m_height = g_looksCam.height;
				m_camSince = GetTickCount64();
				m_cam = Cam::kOn;
				// what was set in LooksMenu stays (the light is still there: SetLight below keeps it)
				s_freeze = g_looksCam.freeze;
				s_light = g_looksCam.light;
				if (g_looksCam.frozen)
					RunTask([]() { SetTimeFrozen(false); });	// FREEZE starts again from "time runs"
				g_looksCam.active = false;
				_MESSAGE("stage: camera taken back from EDIT LOOKS, dressing %s", FormLabel(t).c_str());
			} else if (g_set.camera && cam && t) {
				m_savedFOV = cam->worldFOV;
				m_wasFirstPerson = cam->QCameraEquals(RE::CameraStates::kFirstPerson);
				m_yaw = t->GetHeading();	// camera in front of them
				Preset(0);
				m_camSince = GetTickCount64();
				if (m_wasFirstPerson) {
					m_cam = Cam::kWaitThird;
					RunTask([]() { ForceThirdPerson(); });
				} else {
					m_cam = Cam::kWaitFree;
					m_weEnteredFree = !cam->QCameraEquals(RE::CameraStates::kFree);	// already in tfc: left as it is on close
					RunTask([]() {
						if (auto * c = RE::PlayerCamera::GetSingleton(); c && !c->QCameraEquals(RE::CameraStates::kFree))
							c->ToggleFreeCameraMode(false);
					});
				}
				_MESSAGE("stage: camera %s, dressing %s", m_wasFirstPerson ? "leaving first person" : "entering free camera", FormLabel(t).c_str());
			}
			if (g_looksCam.active)
				RunTask([]() { RestoreLooksCam(); });	// not taken back (no stage camera now)
			m_freeze = s_freeze;
			m_frozen = false;
			m_refreezeAt = GetTickCount64() + 1200;
			if (s_light != LightMode::kOff)
				SetLight(s_light);
			SetView(View::kRows);
		}

		void WardrobeMenu::EndStage(const char * why)
		{
			if (!m_staged)
				return;
			m_staged = false;
			CloseStyle(false);
			if (m_view == View::kPicker)
				ClosePicker(false);
			EndTyping();
			TextEntry(false);
			FlushRebuild(true);
			Unpause();
			const bool handOver = m_keepCam && m_cam == Cam::kOn;	// EDIT LOOKS: camera, light and FREEZE go on in LooksMenu
			if (m_light != LightMode::kOff && !handOver)
				RunTask([]() { LightRemove(); });
			if (m_inputBlocked)
				if (auto * pc = RE::PlayerControls::GetSingleton())
					pc->blockPlayerInput = m_inputWasBlocked;
			m_inputBlocked = false;
			if (m_hudHidden)
				if (auto * ui = RE::UI::GetSingleton())
					if (auto hud = ui->GetMenu("HUDMenu")) {
						hud->menuCanBeVisible = m_hudWasVisible;
						hud->OnMenuDisplayStateChanged();
					}
			m_hudHidden = false;
			if (m_keepCam && m_cam == Cam::kOn) {
				// EDIT LOOKS: the camera stays where it is and keeps circling them while LooksMenu is open
				g_looksCam = { true, m_weEnteredFree, m_wasFirstPerson, m_savedFOV, m_yaw, m_dist, m_height };
				g_looksCam.light = m_light;
				g_looksCam.freeze = m_freeze;
				g_looksCam.frozen = false;
				g_looksCam.lastInput = GetTickCount64() + 1500;	// time runs while LooksMenu opens
				g_looksShown = -1;
				if (m_frozen)
					RunTask([]() { SetTimeFrozen(false); });	// time runs again, free camera stays on
			} else if (m_cam != Cam::kOff) {
				const bool leaveFree = m_weEnteredFree;
				const bool backToFirst = m_wasFirstPerson;
				const float fov = m_savedFOV;
				const bool frozen = m_frozen || m_freeze;	// 1.9: FREEZE may have stopped time
				RunTask([leaveFree, backToFirst, fov, frozen]() {
					auto * c = RE::PlayerCamera::GetSingleton();
					if (!c)
						return;
					if (leaveFree && c->QCameraEquals(RE::CameraStates::kFree))
						c->ToggleFreeCameraMode(false);	// also lets time run again after FREEZE
					else if (frozen) {
						SetTimeFrozen(false);	// 1.9: you were in free camera before: it stays on, but time runs again
						_MESSAGE("stage: time running again (FREEZE was on in your own free camera)");
					}
					if (fov > 1.0F)
						c->worldFOV = fov;
					if (backToFirst)
						ForceFirstPerson();
				});
			}
			m_light = LightMode::kOff;
			m_cam = Cam::kOff;
			m_weEnteredFree = false;
			m_frozen = false;
			m_keepCam = false;
			_MESSAGE("stage: restored (%s)", why);
		}

		void WardrobeMenu::Preset(int p)
		{
			static const float kDist[] = { 250.0F, 130.0F, 62.0F };
			static const float kHeight[] = { 68.0F, 100.0F, 117.0F };
			m_dist = kDist[std::clamp(p, 0, 2)];
			m_height = kHeight[std::clamp(p, 0, 2)];
			m_pan = 0;	// 2.8
		}

		void WardrobeMenu::CameraTick()
		{
			auto * cam = RE::PlayerCamera::GetSingleton();
			RE::Actor * t = Target();
			if (!cam || !t)
				return;
			const ULONGLONG now = GetTickCount64();
			switch (m_cam) {
			case Cam::kWaitThird:
				if (!cam->QCameraEquals(RE::CameraStates::kFirstPerson) && !cam->pipboyMode) {
					m_cam = Cam::kWaitFree;
					m_weEnteredFree = true;
					m_camSince = now;
					RunTask([]() {
						if (auto * c = RE::PlayerCamera::GetSingleton(); c && !c->QCameraEquals(RE::CameraStates::kFree))
							c->ToggleFreeCameraMode(false);
					});
				} else if (now - m_camSince > 3000) {
					_MESSAGE("stage: camera did not leave first person - no stage camera");
					m_cam = Cam::kFailed;
				}
				return;
			case Cam::kWaitFree:
				if (cam->QCameraEquals(RE::CameraStates::kFree)) {
					m_cam = Cam::kOn;
					_MESSAGE("stage: free camera on");
				} else if (now - m_camSince > 3000) {
					_MESSAGE("stage: free camera did not start - no stage camera");
					m_cam = Cam::kFailed;
				}
				if (m_cam != Cam::kOn)
					return;
				break;
			case Cam::kOn:
				break;
			default:
				return;
			}
			auto state = cam->GetCameraCurrentState();
			if (!cam->QCameraEquals(RE::CameraStates::kFree) || !state)
				return;	// the freeze switches the camera off and on for a moment
			auto * fs = static_cast<RE::FreeCameraState *>(state.get());
			const RE::NiPoint3 pos = t->GetPosition();
			// camera on a circle around them; they appear right of the panel (camera moved sideways, looking straight)
			const float fovRad = g_set.cameraFOV * 0.0174532925F;
			const float lateral = 0.30F * m_dist * std::tan(fovRad * 0.5F);
			const float sy = std::sin(m_yaw), cy = std::cos(m_yaw);
			fs->translation.x = pos.x + sy * m_dist + cy * (lateral + m_pan);	// 2.8: + the middle mouse slide
			fs->translation.y = pos.y + cy * m_dist - sy * (lateral + m_pan);
			fs->translation.z = pos.z + m_height;
			fs->rotation.x = 0.0F;
			fs->rotation.y = m_yaw + 3.14159265F;
			fs->upDown = {};
			fs->leftThumbstick = {};
			fs->rightThumbstick = {};
			fs->runInput = false;
			cam->worldFOV = g_set.cameraFOV;
			m_camPos = fs->translation;
		}

		// the light follows its preset: CAMERA (between the camera and them), TOP (above), SIDE (front-left key light)
		void WardrobeMenu::LightTick()
		{
			RE::Actor * t = Target();
			if (m_light == LightMode::kOff || !t || !g_lightRef)
				return;
			const RE::NiPoint3 to = LightSpot(m_light, t->GetPosition(), m_yaw, m_height, m_cam == Cam::kOn ? &m_camPos : nullptr);
			// sent again now and then: the light's 3D may not be there yet the first time
			const float dx = to.x - m_lightAt.x, dy = to.y - m_lightAt.y, dz = to.z - m_lightAt.z;
			const ULONGLONG now = GetTickCount64();
			if (dx * dx + dy * dy + dz * dz < 4.0F && now - m_lightSent < 500)
				return;
			m_lightAt = to;
			m_lightSent = now;
			RunTask([to]() { LightMove(to); });
		}

		// FREEZE: time stops (like the console's tfc 1). The game doesn't redraw gear while time is stopped, so time runs
		// for a moment around every change, then stops again.
		void WardrobeMenu::FreezeTick()
		{
			if (m_cam != Cam::kOn)
				return;
			// time runs only until the game has put the body together again, plus a few frames for the pose
			const ULONGLONG now = GetTickCount64();
			if (RebuildPending())
				m_refreezeAt = now + 1500;	// fallback if the redraw is never seen
			else if (const ULONGLONG sent = LastRebuildRun(); sent && LastBipedBuild() >= sent)
				m_refreezeAt = std::min(m_refreezeAt, LastBipedBuild() + static_cast<ULONGLONG>(g_set.freezeRedrawMs));
			const bool want = m_freeze && now >= m_refreezeAt;
			if (want == m_frozen)
				return;
			m_frozen = want;
			RunTask([want]() { SetTimeFrozen(want); });	// 2.0: keeps the view where it is (no camera flash)
		}

		void WardrobeMenu::Tick()
		{
			const bool active = GameIsActiveWindow();
			// keys
			// = and - are read by the hotkey thread (it opens and closes), so one press is never seen twice
			const bool esc = active && KeyDown(VK_ESCAPE), tab = active && KeyDown(VK_TAB), enter = active && KeyDown(VK_RETURN);
			bool escHit = esc && !m_escWas, tabHit = tab && !m_tabWas, enterHit = enter && !m_enterWas;
			m_escWas = esc;
			m_tabWas = tab;
			m_enterWas = enter;
			// 2.0: KEY waits for a key: the first new press (not a modifier) is the outfit's key, Esc cancels
			if (m_keyCapture >= 0 || m_holsterCapture) {
				if (escHit) {
					StopKeyCapture();
					if (m_view == View::kOutfits)
						RefreshOutfits();
					else if (m_view == View::kRows)
						RefreshRows();
					Status("未更改。");
				} else if (active) {
					std::uint32_t got = 0;
					for (int vk = 8; vk < 255; ++vk) {
						const bool skip = vk == VK_ESCAPE || (vk >= VK_SHIFT && vk <= VK_MENU) || (vk >= VK_LSHIFT && vk <= VK_RMENU) ||
						                  vk == VK_LWIN || vk == VK_RWIN;
						const bool down = !skip && KeyDown(vk);
						if (down && !m_capWas[vk] && !got)
							got = static_cast<std::uint32_t>(vk);
						m_capWas[vk] = down;
					}
					if (got)
						AssignKey(got | (KeyDown(VK_CONTROL) ? kComboCtrl : 0) | (KeyDown(VK_MENU) ? kComboAlt : 0) |
								  (KeyDown(VK_SHIFT) ? kComboShift : 0));
				}
				escHit = tabHit = enterHit = false;	// the key was for KEY, not for the menu
			}
			if (m_leaveOpen) {	// 2.10: Esc = BACK; no other key reaches the menu while the box is up
				if (escHit)
					EndLeave(2);
				escHit = tabHit = enterHit = false;
			}
			if (escHit && m_helpOpen) {
				OpenHelp(false);
				return;
			}
			if (escHit && m_otherRow >= 0) {	// 2.11
				OpenOther(-1);
				m_overConfirm = m_deleteConfirm = -1;
				RefreshOutfits();
				return;
			}
			if (escHit && m_infoOpen) {	// 2.8
				OpenInfo(-1);
				RefreshRows();
				return;
			}
			if (escHit && m_styleOpen) {
				CloseStyle(false);
				Status("");
				return;
			}
			if (escHit && m_lightOpen) {
				OpenLight(false);
				RefreshTop();
				return;
			}
			if (escHit && m_whoOpen) {
				OpenWho(false);
				SetView(m_view);
				return;
			}
			if (escHit && m_modOpen) {
				OpenMods(false);	// Esc closes the plugin list first
				BeginTyping(m_search);
				return;
			}
			if (m_slotOpen && (escHit || enterHit)) {	// 2.5: Enter = the MATCH area, Esc = no change
				if (enterHit)
					PutOn(-1);
				else {
					CloseSlots(false);
					BeginTyping(m_search);
				}
				return;
			}
			if (m_typing && escHit && m_view == View::kPicker) {
				if (!AskLeave(Leave::kRows))	// 2.10
					SetView(View::kRows);	// Esc in the picker's search box: back to the rows
				return;
			}
			if (m_typing) {
				if (escHit || enterHit) {
					const bool wasName = m_typing == &m_name;
					EndTyping();
					if (enterHit && wasName)
						OnClick("outChanges");
				}
			} else if (escHit) {
				if (m_view == View::kPicker) {
					if (!AskLeave(Leave::kRows))	// 2.10
						SetView(View::kRows);
				} else
					RequestClose("Esc");
				return;
			} else if (tabHit) {
				TryClose("Tab");	// 2.10
				return;
			}

			// things that end the dressing session
			auto * p = RE::PlayerCharacter::GetSingleton();
			if (p && (p->IsDead(false) || p->IsInCombat())) {
				RE::SendHUDMessage::ShowHUDMessage(p->IsDead(false) ? "衣橱已关闭。" : "衣橱已关闭：你正处于战斗中。", nullptr, false, false);
				RequestClose("combat / death");
				return;
			}
			if (m_target != kPlayerID) {
				if (const char * why = CantDress(Target())) {
					const std::string n = ActorName(Target());
					if (m_view == View::kPicker)
						ClosePicker(false);
					Unpause();
					m_target = kPlayerID;
					Relight();
					m_yaw = p ? p->GetHeading() : m_yaw;
					SetView(m_view == View::kPicker ? View::kRows : m_view);
					Status("已切回你自己：" + n + why + "。");
				}
			}

			// drag to turn (left button still held), up/down moves the view
			if (m_dragging) {
				if (!KeyDown(VK_LBUTTON) && !KeyDown(VK_RBUTTON))
					m_dragging = false;
				else {
					const double mx = GetNum(m_root, "mouseX"), my = GetNum(m_root, "mouseY");
					m_yaw += static_cast<float>(mx - m_dragX) * 0.012F;
					m_height = std::clamp(m_height + static_cast<float>(my - m_dragY) * 0.25F, 5.0F, 150.0F);
					m_dragX = mx;
					m_dragY = my;
				}
			}
			// 2.8: middle mouse held over the character: slide the camera sideways (and up / down)
			{
				const bool mid = active && KeyDown(VK_MBUTTON);
				const double mx = GetNum(m_root, "mouseX"), my = GetNum(m_root, "mouseY");
				if (mid && !m_panning) {
					const bool overPanel = mx >= kPX && mx <= kPX + kPW && my >= kPY && my <= kPY + kPH;
					if (!overPanel) {
						m_panning = true;
						m_panX = mx;
						m_panY = my;
					}
				} else if (!mid)
					m_panning = false;
				if (m_panning) {
					const float scale = m_dist * 0.0022F;
					m_pan = std::clamp(m_pan + static_cast<float>(mx - m_panX) * scale, -200.0F, 200.0F);
					m_height = std::clamp(m_height + static_cast<float>(my - m_panY) * scale, 5.0F, 150.0F);
					m_panX = mx;
					m_panY = my;
				}
			}
			// scroll bar drag
			if (m_barDrag) {
				if (!KeyDown(VK_LBUTTON) || m_view != View::kPicker)
					m_barDrag = false;
				else {
					const int total = static_cast<int>(m_results.size());
					const int maxScroll = std::max(0, total - kResPool);
					const double trackH = kResPool * kResH - 2;
					const double thumbH = total > 0 ? std::max(24.0, trackH * kResPool / total) : trackH;
					const double y = GetNum(m_pickBar, "mouseY") - thumbH / 2;
					const int s = maxScroll > 0 ? static_cast<int>(std::lround(std::clamp(y / std::max(1.0, trackH - thumbH), 0.0, 1.0) * maxScroll)) : 0;
					if (s != m_resScroll) {
						m_resScroll = s;
						m_hover = -1;
						RefreshPicker();
					}
				}
			}

			// keep the keyboard on the text box while typing (something else may take the focus)
			if (m_typing) {
				Value stage, focus;
				if (m_root.Get("stage", &stage) && stage.IsObject()) {
					stage.GetMember("focus", &focus);
					if (!focus.IsObject() || GetStr(focus, "name") != GetStr(*m_typing, "name"))
						stage.SetMember("focus", *m_typing);
				}
			}

			CameraTick();
			LightTick();
			PreviewHover();
			PreviewStyleHover();
			// 2.0: styles are worked out on the main thread; show the STYLE buttons once they are
			if (const std::uint32_t made = StylesMade(); made != m_stylesSeen) {
				m_stylesSeen = made;
				if (m_view == View::kRows && !m_styleOpen)
					RefreshRows();
				else if (m_view == View::kPicker && !m_modOpen)
					RefreshPicker();	// 2.3: STYLES marks
			}
			FreezeTick();
			FlushRebuild(m_freeze, m_freeze);	// frozen: redraw at once, so time runs for as short as possible (2.15: but not over a body still loading)
		}
	}

	// ---------------------------------------------------------------------- public
	void RegisterMenu()
	{
		if (auto * ui = RE::UI::GetSingleton()) {
			ui->RegisterMenu(kMenuName, WardrobeMenu::Create);
			_MESSAGE("menu: registered");
		}
	}

	bool MenuOpen()
	{
		// an open that never arrived doesn't block the hotkey for ever
		return g_open.load() || (g_opening.load() && GetTickCount64() - g_openingAt.load() < 3000);
	}

	// ---------------------------------------------------------------------- typing: keys kept from other mods (2.15)
	// Nexus report: typing in the search / name boxes set off other mods' hotkeys. We already raise the game's "typing"
	// counter (ControlMap::byTextEntryCount) like the game's own text boxes do; mods that check it stay quiet. Many
	// don't. Every key the game reads goes through MenuControls' list of key handlers, in order (OG 0x12A7E90): the
	// game's own first (the first one feeds the menus' Flash, so our box still gets every key), then the ones mods
	// added. A handler that marks a key "handled - stop" hides it from every handler after it. Ours sits right after the
	// game's own handlers and, ONLY while you type in a Wardrobe box, marks keyboard keys that way, so the mods' handlers
	// (F4SE plugins, and F4SE's script hotkeys) don't see them. Mods that read the keyboard straight from Windows
	// (GetAsyncKeyState, DirectInput) can't be stopped by anyone; they have to check the typing counter themselves.
	namespace
	{
		std::atomic<int> g_keysHeld{ 0 };

		class TypingKeyBlock : public RE::BSInputEventUser
		{
		public:
			bool ShouldHandleEvent(const RE::InputEvent * ev) override
			{
				if (!g_typingInBox.load() || !ev || *ev->eventType != RE::INPUT_EVENT_TYPE::kButton)
					return false;
				const auto * b = static_cast<const RE::ButtonEvent *>(ev);
				return *b->device == RE::INPUT_DEVICE::kKeyboard && g_open.load();
			}

			void OnButtonEvent(const RE::ButtonEvent * b) override
			{
				if (!b || !g_typingInBox.load() || !g_open.load())
					return;
				const_cast<RE::ButtonEvent *>(b)->handled = decltype(b->handled)(RE::InputEvent::HANDLED_RESULT::kStop);
				const int n = ++g_keysHeld;
				if (n <= 3 || n % 200 == 0)
					_MESSAGE("typing: key %02X kept from other mods' key handlers (CHECK ok, %d so far)", static_cast<unsigned>(b->idCode), n);
			}
		};

		std::string ModuleName(const void * p)
		{
			HMODULE mod = nullptr;
			if (!p || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
						  reinterpret_cast<LPCWSTR>(p), &mod) || !mod)
				return "?";
			char path[MAX_PATH] = {};
			if (!GetModuleFileNameA(mod, path, MAX_PATH))
				return "?";
			const char * name = std::strrchr(path, '\\');
			return name ? name + 1 : path;
		}
	}

	// main thread (F4SE task): put our handler right after the game's own key handlers
	void InstallTypingKeyBlock()
	{
		static bool done = false;
		if (done)
			return;
		done = true;
		auto * mc = RE::MenuControls::GetSingleton();
		if (!mc) {
			_MESSAGE("WARNING: typing: no MenuControls - other mods' hotkeys may fire while typing in the Wardrobe");
			return;
		}
		HMODULE exe = GetModuleHandleW(nullptr);
		auto & list = mc->handlers;
		std::uint32_t at = 0;
		std::string order;
		for (std::uint32_t i = 0; i < list.size(); ++i) {
			const void * vt = list[i] ? *reinterpret_cast<void * const *>(list[i]) : nullptr;
			HMODULE mod = nullptr;
			GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(vt), &mod);
			const bool game = mod && mod == exe;
			if (game && at == i)
				at = i + 1;	// still in the game's own run at the front
			order += (i ? ", " : "") + (game ? std::string("game") : ModuleName(vt));
		}
		auto * mine = new TypingKeyBlock();
		list.push_back(mine);
		for (std::uint32_t i = list.size() - 1; i > at; --i)
			std::swap(list[i], list[i - 1]);
		_MESSAGE("typing: key handler placed at %u of %u (before: %s)", at, list.size(), order.c_str());
	}

	namespace
	{
		const char * BlockingMenu()
		{
			static const char * const kMenus[] = { "PauseMenu", "PipboyMenu", "Console", "DialogueMenu", "ContainerMenu", "BarterMenu", "ExamineMenu",
				"WorkshopMenu", "LooksMenu", "LoadingMenu", "MainMenu", "MessageBoxMenu", "TerminalMenu", "TerminalHolotapeMenu", "CookingMenu",
				"LevelUpMenu", "BookMenu", "SPECIALMenu", "VATSMenu", "FavoritesMenu", "LockpickingMenu", "PowerArmorModMenu", "SleepWaitMenu",
				"FaderMenu", "CreditsMenu", "ScopeMenu", "PipboyHolotapeMenu", "CharGenMenu" };
			auto * ui = RE::UI::GetSingleton();
			if (!ui)
				return "UI";
			for (const char * m : kMenus)
				if (ui->GetMenuOpen(m))
					return m;
			return nullptr;
		}
	}

	void ToggleMenu(bool npc)
	{
		if (MenuOpen()) {
			g_closeAsk = "hotkey";	// done in the menu's own update
			return;
		}
		if (GetTickCount64() - g_closedAt.load() < 400)
			return;	// the press that just closed it
		auto * p = RE::PlayerCharacter::GetSingleton();
		if (!p || !p->Get3D())
			return;
		if (const char * m = BlockingMenu()) {
			_MESSAGE("menu: not opened (%s is open)", m);
			return;
		}
		if (p->IsDead(false))
			return;
		if (auto * cm = RE::ControlMap::GetSingleton(); cm && cm->byTextEntryCount > 0)
			return;	// typing somewhere
		std::string why;
		if (p->IsInCombat())
			why = "战斗中无法使用。";
		else if (!npc && InPowerArmor())
			why = "请先脱下动力装甲。";
		std::uint32_t target = kPlayerID;
		if (why.empty() && npc) {
			RE::Actor * a = PickNPC();
			if (!a)
				why = "请先看向某个人。";
			else if (const char * c = CantDress(a))
				why = ActorName(a) + c + "。";
			else
				target = a->GetFormID();
		}
		if (!why.empty()) {
			RE::SendHUDMessage::ShowHUDMessage(why.c_str(), nullptr, false, false);
			return;
		}
		OpenOn(target, false);
	}

	bool KeyCaptureOn() { return g_keyCapture.load(); }

	// 2.0: outfit keys, on you: the outfit with this key (like WEAR); Alt+0 with no outfit on it turns your look off / on
	void OutfitHotkey(std::uint32_t combo)
	{
		if (MenuOpen() || LooksPending())
			return;	// the wardrobe has its own WEAR (and keeps its own copy of the look while open)
		auto * p = RE::PlayerCharacter::GetSingleton();
		if (!p || !p->Get3D() || p->IsDead(false))
			return;
		if (auto * cm = RE::ControlMap::GetSingleton(); cm && cm->byTextEntryCount > 0)
			return;	// typing somewhere
		// 2.5: the holstered weapons key (never also an outfit's key)
		if (const std::uint32_t hk = HolsterKey(); hk && combo == hk) {
			const bool hide = !HolsterHidden(kPlayerID);
			SetHolsterHidden(kPlayerID, hide);
			const char * msg = hide ? "已隐藏收起的武器。" : "已显示收起的武器。";
			_MESSAGE("holster key %s: %s", KeyComboName(combo).c_str(), msg);
			RE::SendHUDMessage::ShowHUDMessage(msg, nullptr, false, false);
			return;
		}
		const auto & outs = Outfits();
		auto         it = std::find_if(outs.begin(), outs.end(), [combo](const Outfit & o) { return o.key == combo; });
		std::string  msg;
		if (it != outs.end()) {
			Look l = it->look;
			l.enabled = true;
			if (it->full)
				l.hide = kFullHide;	// the exact look: no real gear shows
			ForgetHiddenShown(kPlayerID, 0);
			SetLook(kPlayerID, l, ("key " + KeyComboName(combo) + ": outfit " + it->name).c_str());
			msg = "已穿上 " + it->name + "。";
			if (InPowerArmor())
				msg += "（脱下动力装甲后显示）";
		} else if (combo == kLookToggleCombo) {
			Look l = GetLook(kPlayerID);
			if (l.Empty())
				msg = "没有可切换的外观。";
			else {
				l.enabled = !l.enabled;
				SetLook(kPlayerID, l, l.enabled ? "key: look on" : "key: look off");
				msg = l.enabled ? "外观已开启。" : "外观已关闭。";
			}
		} else
			return;	// the outfit was deleted since
		FlushRebuild(true);	// the menu redraws every frame; outside it, redraw now
		_MESSAGE("outfit key %s: %s", KeyComboName(combo).c_str(), msg.c_str());
		RE::SendHUDMessage::ShowHUDMessage(msg.c_str(), nullptr, false, false);
	}

	namespace
	{
		bool OpenOn(std::uint32_t target, bool quiet)
		{
			auto * p = RE::PlayerCharacter::GetSingleton();
			if (!p || !p->Get3D() || p->IsDead(false) || p->IsInCombat() || BlockingMenu() || MenuOpen())
				return false;
			if (target != kPlayerID && CantDress(ActorByID(target))) {
				if (!quiet)
					RE::SendHUDMessage::ShowHUDMessage("现在无法为对方换装。", nullptr, false, false);
				target = kPlayerID;
			}
			if (target == kPlayerID && InPowerArmor())
				return false;
			LoadSettings();
			PruneLooks("menu opened");
			if (!quiet)
				EndLooks(false);	// opened by hand while EDIT LOOKS was waiting: the new wardrobe takes over
			g_closeAsk = nullptr;
			g_openTarget = target;
			g_openingAt = GetTickCount64();
			g_opening = true;
			if (auto * q = RE::UIMessageQueue::GetSingleton())
				q->AddMessage(kMenuName, RE::UI_MESSAGE_TYPE::kShow);
			else
				g_opening = false;
			_MESSAGE("menu: open requested (%s)", target == kPlayerID ? "you" : FormLabel(ActorByID(target)).c_str());
			return true;
		}
	}

	bool LooksPending() { return g_looksStage.load() != 0 || g_looksReopenAt.load() != 0; }

	void LooksWatch() { WatchLooks(); }

	namespace
	{
		bool OpenOn(std::uint32_t target, bool quiet);

		void WatchLooks()
		{
			// 1.9 watchdog: the wardrobe was asked to open again after LooksMenu. If it hasn't within 3 s, give
			// everything back (held NPC, camera, FREEZE, light) instead of leaving it changed.
			if (const ULONGLONG asked = g_looksReopenAt.load(); asked && !g_looksStage.load()) {
				if (g_open.load() || (!g_looksCam.active && !g_heldNPC.load()))
					g_looksReopenAt = 0;	// the wardrobe is open (it took over), or nothing is left to give back
				else if (GetTickCount64() - asked > 3000) {
					g_looksReopenAt = 0;
					_MESSAGE("looks: the wardrobe didn't open again within 3 s - camera and NPC given back");
					ReleaseHeld();
					RestoreLooksCam();
				}
				return;
			}
			const int stage = g_looksStage.load();
			auto * ui = RE::UI::GetSingleton();
			auto * p = RE::PlayerCharacter::GetSingleton();
			if (!stage || !ui)
				return;
			if (!p || p->IsDead(false)) {
				EndLooks(true);
				return;
			}
			const std::uint32_t id = g_looksTarget;
			const ULONGLONG now = GetTickCount64();
			switch (stage) {
			case 1:	// the wardrobe is closing: LooksMenu once it and its camera are gone
			{
				if (now - g_looksSince > 4000) {
					_MESSAGE("looks: the wardrobe didn't get out of the way - LooksMenu not opened");
					RE::SendHUDMessage::ShowHUDMessage("LooksMenu 未能打开。", nullptr, false, false);
					EndLooks(true);
					return;
				}
				auto * cam = RE::PlayerCamera::GetSingleton();
				if (now - g_looksSince < 150 || MenuOpen() || BlockingMenu() || (!g_looksCam.active && cam && cam->QCameraEquals(RE::CameraStates::kFree)))
					return;
				RE::Actor * a = ActorByID(id);
				if (!a) {
					EndLooks(true);
					return;
				}
				char cmd[48];
				if (id == kPlayerID)
					std::snprintf(cmd, sizeof(cmd), "slm 14");
				else {
					// LooksMenu Orbit Camera (and the console) look at the console's selected reference for NPCs
					g_prevPick = RE::Console::GetPickRef();
					g_pickSet = true;
					RE::Console::GetPickRef() = a->GetHandle();
					std::snprintf(cmd, sizeof(cmd), "slm %X", id);
				}
				g_looksStage = 2;
				g_looksSince = now;
				RunConsole(cmd, nullptr);
				return;
			}
			case 2:	// asked: wait for LooksMenu
				if (ui->GetMenuOpen("LooksMenu")) {
					g_looksStage = 3;
					_MESSAGE("looks: LooksMenu open");
				} else if (now - g_looksSince > 5000) {
					_MESSAGE("looks: LooksMenu did not open");
					RE::SendHUDMessage::ShowHUDMessage("LooksMenu 未能打开。", nullptr, false, false);
					EndLooks(true);
				}
				return;
			case 3:	// open: wait for it to close
				if (ui->GetMenuOpen("LooksMenu"))
					return;
				if (!g_set.reopenAfterLooks) {
					EndLooks(true);
					return;
				}
				g_looksStage = 4;
				g_looksSince = now;
				[[fallthrough]];
			default:	// closed: the wardrobe again on the same person once nothing is in the way (up to 3 s)
				if (now - g_looksSince > 3000) {
					_MESSAGE("looks: LooksMenu closed - wardrobe not reopened (something stayed in the way)");
					EndLooks(true);
					return;
				}
				if (BlockingMenu() || MenuOpen() || p->IsInCombat())
					return;
				if (id != kPlayerID && CantDress(ActorByID(id))) {
					EndLooks(true);
					return;
				}
				EndLooks(false);	// the wardrobe takes over a held NPC (and lets them go if it can't)
				_MESSAGE("looks: LooksMenu closed - wardrobe again");
				if (!OpenOn(id, true)) {
					ReleaseHeld();
					RestoreLooksCam();
				} else
					g_looksReopenAt = GetTickCount64();	// watched: given back if the wardrobe never opens
				return;
			}
		}
	}

	bool LooksCameraOn() { return g_looksCam.active && g_looksStage.load() != 0; }

	namespace
	{
		// ------------------------------------------------------------------ EDIT LOOKS: mouse wheel zoom
		// The game reads the mouse itself, so the wheel is seen with a low-level mouse hook, installed only while
		// the wardrobe camera is on in LooksMenu. Wheel over the character's side of the screen (left 60 %, or right
		// with LooksCameraLeft=0) or with right mouse held zooms and is kept from LooksMenu; elsewhere LooksMenu gets it.
		HHOOK g_mouseHook = nullptr;

		bool WheelIsOurs()
		{
			HWND fg = GetForegroundWindow();
			DWORD pid = 0;
			if (!fg || !GetWindowThreadProcessId(fg, &pid) || pid != GetCurrentProcessId())
				return false;
			if (GetAsyncKeyState(VK_RBUTTON) & 0x8000)
				return true;
			POINT p{};
			RECT rc{};
			if (!GetCursorPos(&p) || !ScreenToClient(fg, &p) || !GetClientRect(fg, &rc) || rc.right <= 0)
				return false;
			const double x = static_cast<double>(p.x) / rc.right;
			return g_set.looksCameraLeft ? x < 0.6 : x > 0.4;
		}

		LRESULT CALLBACK MouseHook(int code, WPARAM wp, LPARAM lp)
		{
			if (code == HC_ACTION && wp == WM_MOUSEWHEEL && LooksCameraOn() && WheelIsOurs()) {
				const auto * m = reinterpret_cast<const MSLLHOOKSTRUCT *>(lp);
				g_looksWheel += static_cast<short>(HIWORD(m->mouseData));
				return 1;	// zoom only, LooksMenu doesn't scroll too
			}
			return CallNextHookEx(nullptr, code, wp, lp);
		}

		// its own thread with a message loop (a low-level hook needs one); idle while EDIT LOOKS isn't running
		void MouseHookThread()
		{
			for (;;) {
				if (!LooksCameraOn()) {
					if (g_mouseHook) {
						UnhookWindowsHookEx(g_mouseHook);
						g_mouseHook = nullptr;
					}
					std::this_thread::sleep_for(std::chrono::milliseconds(100));
					continue;
				}
				if (!g_mouseHook) {
					g_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, MouseHook, GetModuleHandleW(nullptr), 0);
					_MESSAGE("looks: mouse wheel hook %s", g_mouseHook ? "on" : "FAILED");
				}
				MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
				MSG msg;
				while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
					TranslateMessage(&msg);
					DispatchMessageW(&msg);
				}
			}
		}

		void StartMouseHookThread()
		{
			static std::once_flag once;
			std::call_once(once, []() { std::thread(MouseHookThread).detach(); });
		}

		// ------------------------------------------------------------------ EDIT LOOKS: FREEZE / LIGHT in LooksMenu
		// FREEZE there: time runs while you click or type (so LooksMenu's changes show) and stops a moment after.
		void LooksFreezeTick(LooksCam & lc)
		{
			const ULONGLONG now = GetTickCount64();
			bool input = KeyDown(VK_LBUTTON) || KeyDown(VK_MBUTTON);
			for (int vk = 0x08; !input && vk <= 0xFE; ++vk)
				if (vk != VK_RBUTTON && (GetAsyncKeyState(vk) & 0x8000))
					input = true;
			if (input && GameIsActiveWindow())
				lc.lastInput = std::max(lc.lastInput, now);
			const bool want = lc.freeze && now > lc.lastInput + 600;
			if (want == lc.frozen)
				return;
			lc.frozen = want;
			SetTimeFrozen(want);
		}

		// The bar: two buttons top left inside LooksMenu's own clip. Clicks are read from Windows in the movie's frame
		// (Flash in LooksMenu only reports some clicks) and handed to the camera tick. A click there can also reach
		// LooksMenu: in the face menu the game then starts sculpting the highlighted part, which is undone at once
		// with LooksMenu's Cancel (as LooksMenu Search does).
		constexpr double kBarX = 30, kBarY = 30, kBarBtnW = 150, kBarBtnH = 26, kBarGap = 8;
		std::string g_barPath;	// LooksMenu's clip
		int         g_barMode = -1;	// LooksMenu's menuMode last frame
		ULONGLONG   g_barDownAt = 0;	// last press on our bar
		int         g_barDrawn = -2;	// what the bar shows now
		bool        g_barWasDown = true;
		std::atomic<bool> g_barQueued{ false };	// an InstallLooksBar UI task is waiting

		bool BarChild(MovieRoot * r, Value & parent, const char * name, Value * out)
		{
			if (!r || !parent.Ok())
				return false;
			Value nm;
			r->CreateString(&nm, name);
			Value res;
			parent.Call("getChildByName", &res, &nm, 1);
			*out = res;
			return out->Ok();
		}

		void DrawBarButton(Value & b, bool on)
		{
			Clear(b);
			if (on)
				Box(b, 0, 0, kBarBtnW, kBarBtnH, 0x8C6418, 0.95, 1.0, 0xFFC864);
			else
				Box(b, 0, 0, kBarBtnW, kBarBtnH, 0x000000, 0.6, 0.85);
		}

		void WatchSculpt(MovieView * view, Value & menu)
		{
			Value mv;
			if (!menu.Get("menuMode", &mv))
				return;
			const int mode = static_cast<int>(Num(mv, -1));
			const int prev = g_barMode;
			g_barMode = mode;
			if (prev < 0 || mode == prev)
				return;
			const bool fromMenu = prev == 1 || prev == 4;	// face / hair list
			const bool toEdit = mode == 3 || mode == 5;	// sculpt / feature edit
			if (!fromMenu || !toEdit || !g_barDownAt || GetTickCount64() - g_barDownAt > 1000)
				return;
			Value args[2];
			Root(view)->CreateString(&args[0], "Cancel");
			args[1] = Value(false);
			menu.Call("ProcessUserEvent", nullptr, args, 2);
			Value back;
			if (menu.Get("menuMode", &back) && static_cast<int>(Num(back, -1)) != prev)
				menu.Set("menuMode", Value(static_cast<double>(prev)));
			g_barMode = prev;
			_MESSAGE("looks: click on the bar reached LooksMenu (mode %d -> %d), undone", prev, mode);
		}

		// every LooksMenu frame
		void BarFrame(MovieView * view)
		{
			Value menu, bar;
			if (!GetVar(view, g_barPath.c_str(), &menu) || !BarChild(Root(view), menu, "wwLooksBar", &bar))
				return;
			const bool on = g_looksBar && LooksCameraOn();
			SetBool(bar, "visible", on);
			if (!on)
				return;
			// a press on a button (left mouse, game window active)
			const bool down = GameIsActiveWindow() && KeyDown(VK_LBUTTON);
			if (down && !g_barWasDown) {
				const double mx = GetNum(bar, "mouseX", -1), my = GetNum(bar, "mouseY", -1);
				if (my >= 0 && my <= kBarBtnH && mx >= 0 && mx <= 2 * kBarBtnW + kBarGap) {
					g_barDownAt = GetTickCount64();
					if (mx <= kBarBtnW)
						g_looksAsk = 1;
					else if (mx >= kBarBtnW + kBarGap)
						g_looksAsk = 2;
				} else
					g_barDownAt = 0;	// a click elsewhere: what LooksMenu does with it is the user's
			}
			g_barWasDown = down;
			WatchSculpt(view, menu);
			// labels
			const int shown = g_looksShown.load();
			if (shown < 0 || shown == g_barDrawn)
				return;
			g_barDrawn = shown;
			const bool freeze = shown >= 16;
			const int light = shown & 15;
			Value fb, lb, ft, lt;
			if (BarChild(Root(view), bar, "wwFreeze", &fb) && BarChild(Root(view), fb, "tf", &ft)) {
				DrawBarButton(fb, freeze);
				SetStr(Root(view), ft, "text", freeze ? "冻结：开" : "冻结：关");
			}
			if (BarChild(Root(view), bar, "wwLight", &lb) && BarChild(Root(view), lb, "tf", &lt)) {
				DrawBarButton(lb, light != 0);
				SetStr(Root(view), lt, "text", kLightNames[std::clamp(light, 0, 3)]);
			}
		}

		class BarFrameFn : public Handler
		{
		public:
			void Run(MovieView * view, Value *, std::uint32_t) override { BarFrame(view); }
		};

		// once LooksMenu is open (main thread)
		void InstallLooksBar()
		{
			static ULONGLONG s_tried = 0;
			const ULONGLONG now = GetTickCount64();
			if (now - s_tried < 300)
				return;
			s_tried = now;
			auto * ui = RE::UI::GetSingleton();
			if (!ui || !ui->GetMenuOpen("LooksMenu"))
				return;
			auto lm = ui->GetMenu("LooksMenu");
			MovieView * view = lm ? lm->uiMovie.get() : nullptr;
			MovieRoot * r = Root(view);
			if (!r)
				return;
			Value menu;
			g_barPath.clear();
			for (const char * path : { "root.LooksMenu_mc", "root.Menu_mc" }) {
				Value m, panel;
				if (GetVar(view, path, &m) && m.Get("FeaturePanel_mc", &panel) && panel.Ok()) {
					g_barPath = path;
					menu = m;
					break;
				}
			}
			if (g_barPath.empty()) {
				_MESSAGE("looks: LooksMenu clip not found - no FREEZE / LIGHT buttons there");
				g_looksBar = true;	// don't keep trying
				return;
			}
			g_barMode = -1;
			g_barDownAt = 0;
			g_barDrawn = -2;
			g_barWasDown = true;
			Value existing;
			if (BarChild(r, menu, "wwLooksBar", &existing)) {
				g_looksBar = true;	// same movie as last time: listener and bar are there
				return;
			}
			// the text style of LooksMenu's own labels (its font is embedded in that movie)
			Value fmt, label;
			bool embed = true;
			if (GetVar(view, (g_barPath + ".FeaturePanel_mc.Brackets_mc.Label_tf").c_str(), &label)) {
				Call0(label, "getTextFormat", &fmt);
				Value e;
				if (label.Get("embedFonts", &e) && e.IsBoolean())
					embed = e.GetBoolean();
			}
			if (!fmt.Ok()) {
				r->CreateObject(&fmt, "flash.text.TextFormat");
				SetStr(r, fmt, "font", "$MAIN_Font");
			}
			SetNum(fmt, "size", 15);
			SetNum(fmt, "color", 0xFFFFFF);
			SetBool(fmt, "bold", true);
			SetStr(r, fmt, "align", "center");

			Value bar;
			r->CreateObject(&bar, "flash.display.MovieClip");
			if (!bar.Ok())
				return;
			SetStr(r, bar, "name", "wwLooksBar");
			SetNum(bar, "x", kBarX);
			SetNum(bar, "y", kBarY);
			SetBool(bar, "mouseEnabled", false);
			SetBool(bar, "mouseChildren", false);
			const char * names[2] = { "wwFreeze", "wwLight" };
			for (int i = 0; i < 2; ++i) {
				Value b, tf;
				r->CreateObject(&b, "flash.display.MovieClip");
				r->CreateObject(&tf, "flash.text.TextField");
				if (!b.Ok() || !tf.Ok())
					return;
				SetStr(r, b, "name", names[i]);
				SetNum(b, "x", i * (kBarBtnW + kBarGap));
				DrawBarButton(b, false);
				SetStr(r, tf, "name", "tf");
				SetBool(tf, "embedFonts", embed);
				tf.Set("defaultTextFormat", fmt);
				SetNum(tf, "y", 3);
				SetNum(tf, "width", kBarBtnW);
				SetNum(tf, "height", kBarBtnH - 2);
				SetBool(tf, "selectable", false);
				SetBool(tf, "mouseEnabled", false);
				SetStr(r, tf, "text", "");
				Call1(b, "addChild", tf);
				Call1(bar, "addChild", b);
			}
			Value hint, hfmt;
			r->CreateObject(&hint, "flash.text.TextField");
			if (hint.Ok()) {
				if (fmt.Ok()) {
					Call0(label, "getTextFormat", &hfmt);
					if (!hfmt.Ok())
						r->CreateObject(&hfmt, "flash.text.TextFormat");
					SetNum(hfmt, "size", 13);
					SetNum(hfmt, "color", 0xBBBBBB);
					SetStr(r, hfmt, "align", "left");
					hint.Set("defaultTextFormat", hfmt);
				}
				SetStr(r, hint, "name", "hint");
				SetBool(hint, "embedFonts", embed);
				SetNum(hint, "y", kBarBtnH + 4);
				SetNum(hint, "width", 2 * kBarBtnW + kBarGap + 120);
				SetNum(hint, "height", 20);
				SetBool(hint, "selectable", false);
				SetBool(hint, "mouseEnabled", false);
				SetStr(r, hint, "text", "右键拖动：旋转 / 上下移动。滚轮或 Page Up / Down：缩放。");
				Call1(bar, "addChild", hint);
			}
			Call1(menu, "addChild", bar);
			Value root, frame;
			if (GetVar(view, "root", &root)) {
				MakeFunction<BarFrameFn>(&frame, r);
				AddListener(r, root, "enterFrame", frame);
			}
			g_looksBar = true;
			_MESSAGE("looks: FREEZE / LIGHT buttons added to LooksMenu (%s)", g_barPath.c_str());
		}

		// clicks on the bar (asked by the movie) are done here, on the main thread
		void LooksBarTick()
		{
			LooksCam & lc = g_looksCam;
			StartMouseHookThread();
			switch (g_looksAsk.exchange(0)) {
			case 1:
				lc.freeze = !lc.freeze;
				lc.lastInput = GetTickCount64();
				_MESSAGE("looks: FREEZE %s", lc.freeze ? "on" : "off");
				break;
			case 2:
			{
				const LightMode was = lc.light;
				lc.light = static_cast<LightMode>((static_cast<int>(was) + 1) % static_cast<int>(LightMode::kCount));
				if (was == LightMode::kOff)
					LightPlace(g_looksTarget);
				else if (lc.light == LightMode::kOff)
					LightRemove();
				lc.lightAt = {};
				lc.lightSent = 0;
				_MESSAGE("looks: %s", kLightNames[static_cast<int>(lc.light)]);
				break;
			}
			default:
				break;
			}
			LooksFreezeTick(lc);
			g_looksShown = (lc.freeze ? 16 : 0) + static_cast<int>(lc.light);
			auto * ui = RE::UI::GetSingleton();
			if (ui && !ui->GetMenuOpen("LooksMenu"))
				g_looksBar = false;	// not open (yet / any more)
			else if (!g_looksBar && !g_barQueued.exchange(true)) {
				// 1.9: LooksMenu's movie is changed from the game's UI task queue, not from a plain task
				if (const auto * t = F4SE::GetTaskInterface())
					t->AddUITask([]() {
						g_barQueued = false;
						if (!g_looksBar && LooksCameraOn())
							InstallLooksBar();
					});
				else
					g_barQueued = false;
			}
		}
	}

	// EDIT LOOKS: the wardrobe's camera circles the character while LooksMenu is open (right mouse drag turns and
	// moves up / down, Page Up / Page Down closer / further)
	void LooksCameraTick()
	{
		g_looksCamQueued = false;
		if (!g_looksCam.active || g_looksStage.load() == 0)
			return;
		auto * cam = RE::PlayerCamera::GetSingleton();
		RE::Actor * t = ActorByID(g_looksTarget);
		if (!cam || !t || !cam->QCameraEquals(RE::CameraStates::kFree))
			return;
		auto state = cam->GetCameraCurrentState();
		if (!state)
			return;
		LooksCam & lc = g_looksCam;
		if (GameIsActiveWindow()) {
			POINT p{};
			GetCursorPos(&p);
			if (KeyDown(VK_RBUTTON)) {
				if (g_looksDrag) {
					lc.yaw += static_cast<float>(p.x - g_looksCursor.x) * 0.008F;
					lc.height = std::clamp(lc.height + static_cast<float>(p.y - g_looksCursor.y) * 0.4F, 15.0F, 190.0F);
				}
				g_looksDrag = true;
				g_looksCursor = p;
			} else
				g_looksDrag = false;
			if (KeyDown(VK_PRIOR))
				lc.dist = std::max(35.0F, lc.dist * 0.97F);
			if (KeyDown(VK_NEXT))
				lc.dist = std::min(450.0F, lc.dist / 0.97F);
			// mouse wheel (seen by the mouse hook): over the character's side of the screen, or with right mouse held
			if (const int w = g_looksWheel.exchange(0))
				lc.dist = std::clamp(lc.dist * std::pow(0.88F, static_cast<float>(w) / 120.0F), 35.0F, 450.0F);
		} else
			g_looksWheel = 0;
		LooksBarTick();
		auto * fs = static_cast<RE::FreeCameraState *>(state.get());
		const RE::NiPoint3 pos = t->GetPosition();
		const float fovRad = g_set.cameraFOV * 0.0174532925F;
		const float lateral = (g_set.looksCameraLeft ? -0.30F : 0.30F) * lc.dist * std::tan(fovRad * 0.5F);
		const float sy = std::sin(lc.yaw), cy = std::cos(lc.yaw);
		fs->translation.x = pos.x + sy * lc.dist + cy * lateral;
		fs->translation.y = pos.y + cy * lc.dist - sy * lateral;
		fs->translation.z = pos.z + lc.height;
		fs->rotation.x = 0.0F;
		fs->rotation.y = lc.yaw + 3.14159265F;
		fs->upDown = {};
		fs->leftThumbstick = {};
		fs->rightThumbstick = {};
		fs->runInput = false;
		cam->worldFOV = g_set.cameraFOV;

		// LIGHT follows the camera as in the wardrobe
		if (lc.light != LightMode::kOff && g_lightRef) {
			const RE::NiPoint3 to = LightSpot(lc.light, pos, lc.yaw, lc.height, &fs->translation);
			const float dx = to.x - lc.lightAt.x, dy = to.y - lc.lightAt.y, dz = to.z - lc.lightAt.z;
			const ULONGLONG now = GetTickCount64();
			if (dx * dx + dy * dy + dz * dz >= 4.0F || now - lc.lightSent >= 500) {
				lc.lightAt = to;
				lc.lightSent = now;
				LightMove(to);
			}
		}
	}

	bool LooksCameraQueue() { return !g_looksCamQueued.exchange(true); }

	void CloseMenuNow(const char * why)
	{
		if (MenuOpen())
			g_closeAsk = why;	// done in the menu's own update
		g_opening = false;
	}

	void StageRefs(std::uint32_t & light, std::uint32_t & heldNPC)
	{
		light = g_lightRef.load();
		heldNPC = g_heldNPC.load();
	}

	void SetStageLeftovers(std::uint32_t light, std::uint32_t heldNPC)
	{
		g_leftLight = light;
		g_leftHeld = heldNPC;
	}

	void ForgetWorld()
	{
		// 1.9: a load (or new game) during EDIT LOOKS: field of view and FREEZE go back as on a normal end. The light
		// and the held NPC belong to the old game (the co-save leftovers handle those).
		if (g_looksCam.active) {
			const LooksCam lc = g_looksCam;
			g_looksCam.active = false;
			auto restore = [lc]() {
				auto * c = RE::PlayerCamera::GetSingleton();
				if (!c)
					return;
				if (c->QCameraEquals(RE::CameraStates::kFree)) {
					if (lc.leaveFree)
						c->ToggleFreeCameraMode(false);
					else if (lc.frozen || lc.freeze)
						SetTimeFrozen(false);
				}
				if (lc.fov > 1.0F)
					c->worldFOV = lc.fov;
				_MESSAGE("looks: camera given back (game loading)");
			};
			if (GetCurrentThreadId() == g_mainThread)
				restore();
			else
				RunTask(restore);
		}
		g_looksReopenAt = 0;
		g_lightRef = 0;
		g_heldNPC = 0;
		g_leftLight = g_leftHeld = 0;
		g_looksStage = 0;
		g_looksTarget = 0;
		g_pickSet = false;
		g_prevPick = {};
		g_looksCam.active = false;
		g_looksBar = false;
		s_hiddenShown.clear();	// IDs belong to the old save
	}

	void CleanLeftovers()
	{
		const std::uint32_t light = std::exchange(g_leftLight, 0), held = std::exchange(g_leftHeld, 0);
		if (light)
			RemoveLight(light);
		if (RE::Actor * a = held ? ActorByID(held) : nullptr; a && static_cast<const RE::ActorState &>(*a).lifeState == 6) {
			RunConsole("SetRestrained 0", a);	// held by the wardrobe when the save was made
			_MESSAGE("load: %s let go (saved while the wardrobe held them)", FormLabel(a).c_str());
		}
	}
}
