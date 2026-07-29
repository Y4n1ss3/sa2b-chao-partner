#include "stdafx.h"
#include "SA2ModLoader.h"
#include "FunctionHook.h"
#include "UsercallFunctionHandler.h"
#include "Trampoline.h"
#include "common.h"
#include "utils.h"
#include "chao.h"
#include "water.h"
#include "menu.h"

HelperFunctions HelperFunctionsGlobal;

std::string ModConfigPath;

extern bool AskToConsumeDrives; // Forward declaration for SaveModSettings

#define TRAMPOLINE(name) ((decltype(name##_r)*)name##_t->Target())

FunctionHook<void> LoadLevelInit_hook(0x43CB10);
FunctionHook<void> LoadLevelManager_hook(0x43CB50);
FunctionHook<void> LoadLevelDestroy_hook(0x454CC0);
FunctionHook<void, int> ChangeChaoStage_hook(0x52B5B0);
FunctionHook<void, int> RunObjectIndex_hook(0x46F8C0);
FunctionHook<void> ALW_Create_hook(0x530B80);  // garden world creation, fires after garden save file is read
FunctionHook<void, ObjectMaster*> ItemBoxAirExec_hook(0x6C8EF0);
UsercallFuncVoid(ItemBoxCollision_hook, (ObjectMaster* obj), (obj), 0x6C8090, rEDI);
UsercallFunc(BOOL, EnemyCheckDamage_hook, (EntityData1* data, EnemyData* edata), (data, edata), 0x47AA70, rEAX, rEAX, stack4);
UsercallFunc(BOOL, AL_GetRandomAttrPos_hook, (void* buf, NJS_POINT3* pos, int num), (buf, pos, num), 0x534F80, rEAX, rEAX, rEDI, stack4);
FunctionHook<int, EntityData1*, CharObj2Base*> DamagePlayer_hook(0x473800);

FunctionHook<void, ObjectMaster*> startGoalExec_hook(0x6227A0);
FunctionHook<void, ObjectMaster*> execTotalBossScore_hook(0x452400);

void CallGameChaoSave(char* path, void* buffer, int count)
{
	uint8_t* pCall = (uint8_t*)0x52E2AC;
	if (*pCall == 0xE8)
	{
		int32_t relOffset = *(int32_t*)(pCall + 1);
		void* targetFunc = (void*)(pCall + 5 + relOffset);

		__asm
		{
			push [count]
			mov edx, [buffer]
			mov ecx, [path]
			call targetFunc
			add esp, 4
		}
	}
	else
	{
		WriteSaveFileThing(path, buffer, count);
	}
}

void SaveChaoDataNow()
{
	char* pSave = GetChaoSavePointer();
	if (pSave)
	{
		const char* path = HelperFunctionsGlobal.GetChaoSavePath();
		AddChaoSaveSignature(pSave, (char*)"SONIC2B__ALF");
		WriteChaoSaveChecksum(pSave);
		CallGameChaoSave((char*)path, pSave, 65536);
		
		if (DebugConsole)
			printf("[sa2b-chao-partner] Saved Chao data directly to %s\n", path);
	}
}

bool LevelGoalHit = false;

void __cdecl startGoalExec_r(ObjectMaster* tp)
{
	if (!tp->Data1.Entity->NextAction)
	{
		tp->Data1.Entity->NextAction = 1;
		LevelGoalHit = true;
		SaveChaoDataNow();
	}
	startGoalExec_hook.Original(tp);
}

void __cdecl execTotalBossScore_r(ObjectMaster* tp)
{
	if (!tp->Data1.Entity->NextAction)
	{
		tp->Data1.Entity->NextAction = 1;
		LevelGoalHit = true;
		SaveChaoDataNow();
	}
	execTotalBossScore_hook.Original(tp);
}

// Holds stat gains captured from ChaoSlots[] right after LoadLevelInit.Original() restores
// from pParamGC. Re-applied in ALW_Create_r after the garden's own save file re-read wipes them.
struct PendingChaoRestore
{
	bool valid;
	int slotIndex;
	char statLevels[8];    // captured StatLevels  (= CHAO_PARAM_GC::Lev)
	char statFractions[8]; // captured *Fractions  (= CHAO_PARAM_GC::Exp)
	short statPoints[8];   // captured StatPoints  (= CHAO_PARAM_GC::Skill)
};
static PendingChaoRestore pendingRestore[2] = {};


bool ChaoAssist = false;

bool EnableManualAttack = true;
bool EnableManualPowerUp = true;


float StaminaMax = 100.0f;
float AttackStaminaCost = 5.0f;
float PowerUpStaminaCostPerSec = 20.0f;

float PowerUpBoostPercent = 15.0f;
float PowerUpMaxBoostPercent = 50.0f;
uint16_t PowerUpDurationFrames = 60; // ~1s grace window after release, at 60fps

uint16_t AutoCollectAfter = 10;
bool AutoCollectDrives = true;
bool AskToConsumeDrives = true; // Ask Yes/No when picking up Drives
bool AutoCollectAnimals = true;

int MinMoodToHelp = -50;
int MaxHungerToHelp = 200;
bool EnableMoodGating = false; // OFF by default: Chao always attacks regardless of Mood/Hunger
bool DebugConsole = false;

bool EnableRingGuardian = true;
bool EnableRingDefense = true;
int RingSaveLimit = 5;
bool EnableAttackTelegraph = true;
uint16_t AttackTelegraphFrames = 20; // ~0.33s at 60fps
int AttackTelegraphIconType = 1; // Confirmed in-game: 1 = "!" head bubble (not "?" as first assumed)
uint16_t CaptureSequenceStepFrames = 15; // ~0.25s per step at 60fps
float DriveStatGainPercent = 0.20f; // confirmed via community wiki: ~20% of a stat bar per Chaos Drive

ChaoLeash CarriedChao[8] = {};

static void(*ChaoConstructor_CWE)();

static void ChaoConstructor_Level()
{
	if (ChaoConstructor_CWE)
	{
		ChaoConstructor_CWE();
	}
	else
	{
		LoadTextureList((char*)"AL_MINI_PARTS_TEX", (NJS_TEXLIST*)0x1366AE4);
	}

	LoadTextureList((char*)"AL_BODY", (NJS_TEXLIST*)0x13669FC);
	LoadTextureList((char*)"AL_jewel", (NJS_TEXLIST*)0x1366AD4);
	LoadTextureList((char*)"AL_ICON", (NJS_TEXLIST*)0x1366ACC);
	LoadTextureList((char*)"AL_EYE", (NJS_TEXLIST*)0x1366AC4);
	LoadTextureList((char*)"AL_MOUTH", (NJS_TEXLIST*)0x1366ADC);
	LoadTextureList((char*)"AL_COMMON_TEX", (NJS_TEXLIST*)0x1366AB4);
	LoadTextureList((char*)"AL_TEX_COMMON", (NJS_TEXLIST*)0x1366ABC);
	LoadChaoPalette();
}

// Applies (or removes) the temporary power-up buff on a player's PhysData.
// This REPLACES the old SetChaoPowerups, which was called once per LoadChaoLevel
// (i.e. once per respawn/checkpoint) and *added* to PhysData without ever resetting
// it -- so on every retry the bonus stacked on top of itself, and a moderately
// strong Chao would eventually turn a small jump into a launch into orbit.
//
// Fix: capture the player's real baseline exactly once per level entry, then every
// frame either set PhysData to baseline*(1+pct) while the buff is active, or back to
// plain baseline otherwise. Nothing ever accumulates.
void ApplyChaoPowerUp(int playerid)
{
	if (playerid < 0 || playerid >= 8) return;

	auto& leash = CarriedChao[playerid];
	if (leash.mode == ChaoLeashMode_Disabled) return;

	auto pwp = MainCharObj2[playerid];
	if (!pwp) return;

	if (!leash.physBaseCaptured)
	{
		leash.basePhysRunSpeed = pwp->PhysData.RunSpeed;
		leash.basePhysJumpSpeed = pwp->PhysData.JumpSpeed;
		leash.basePhysSpeedCapH = pwp->PhysData.SpeedCapH;
		leash.physBaseCaptured = true;
	}

	if (leash.custom.powerUpActive)
	{
		float pct = min(PowerUpMaxBoostPercent, PowerUpBoostPercent) / 100.0f;
		pwp->PhysData.RunSpeed = leash.basePhysRunSpeed * (1.0f + pct);
		pwp->PhysData.JumpSpeed = leash.basePhysJumpSpeed * (1.0f + pct);
		pwp->PhysData.SpeedCapH = leash.basePhysSpeedCapH * (1.0f + pct);
	}
	else
	{
		pwp->PhysData.RunSpeed = leash.basePhysRunSpeed;
		pwp->PhysData.JumpSpeed = leash.basePhysJumpSpeed;
		pwp->PhysData.SpeedCapH = leash.basePhysSpeedCapH;
	}
}

static void LoadChaoLevel(int id)
{
	if (!WorldMasterTask)
	{
		ALW_Create();
	}

	// Fake waypoints so that AL_GetRandomAttrPos runs
	if (!*(int*)0x1A1693C) *(int*)0x1A1693C = 1;
	if (!*(int*)0x1A1D958) *(int*)0x1A1D958 = 1;
	if (!*(int*)0x1A1E95C) *(int*)0x1A1E95C = 1;

	auto player = MainCharObj1[id];
	NJS_POINT3 pos = { 0.0f, 0.0f, 0.0f };

	if (player && CarriedChao[id].mode == ChaoLeashMode_Free)
	{
		PutBehindPlayer(&pos, player, 5.0f);
	}

	auto chao = CreateChao(CarriedChao[id].data, 0, 0, &pos, 0);
	chao->Data1.Chao->entity.Index = id;

	if (CarriedChao[id].mode == ChaoLeashMode_Fly)
	{
		chao->Data1.Chao->entity.Status |= StatusChao_FlyPlayer;
	}

	// Reset transient state that invalidates across level reloads / deaths
	CarriedChao[id].custom.pendingChaosDrive = nullptr;
	CarriedChao[id].custom.captureSequenceStep = 0;
	CarriedChao[id].custom.playTwirlNextFrame = false;
	CarriedChao[id].custom.powerUpActive = false;
	CarriedChao[id].custom.powerUpTimer = 0;
	CarriedChao[id].custom.attackTelegraphTimer = 0;
	CarriedChao[id].custom.currentAnimation = -1;
	CarriedChao[id].custom.stamina = StaminaMax; // restore full stamina on respawn
}

static void ClearChao(int player)
{
	if (CarriedChao[player].mode != ChaoLeashMode_Disabled)
	{
		delete CarriedChao[player].data;
		CarriedChao[player].data = nullptr;
		CarriedChao[player].liveParam = nullptr;
		CarriedChao[player].mode = ChaoLeashMode_Disabled;
	}
}

static void ALW_Create_r()
{
	ALW_Create_hook.Original();

	if (CurrentLevel == LevelIDs_ChaoWorld)
	{
		for (int i = 0; i < 2; ++i)
		{
			if (pendingRestore[i].valid)
			{
				int slot = pendingRestore[i].slotIndex;
				
				// Re-apply the captured stat gains to ChaoSlots now that the garden
				// has finished reading its own save file.
				memcpy(ChaoSlots[slot].data.StatLevels, pendingRestore[i].statLevels, 8);
				memcpy(ChaoSlots[slot].data.StatPoints, pendingRestore[i].statPoints, 8 * sizeof(short));
				memcpy(&ChaoSlots[slot].data.SwimFraction, pendingRestore[i].statFractions, 8);
				
				pendingRestore[i].valid = false;
				
				if (DebugConsole)
				{
					printf("[P%d] ALW_Create: restored stats to ChaoSlots[%d]\n", i, slot);
				}
			}
		}
	}
}

// Load chao data at the level initialization
static void LoadLevelInit_r()
{
	LoadLevelInit_hook.Original();

	// The carried chao is removed if going back to the chao world
	// If it's a level, we load chao data

	if ((CarriedChao[0].mode != ChaoLeashMode_Disabled || CarriedChao[1].mode != ChaoLeashMode_Disabled) && 
		(CurrentLevel < 70 || CurrentLevel > 71))
	{
		if (CurrentLevel == LevelIDs_ChaoWorld)
		{
			// LoadLevelInit_hook.Original() (above) copies pParamGC → ChaoSlots[], giving us
			// correctly-updated stat values right now. However, the garden then re-reads its
			// OWN save file (a separate file), which overwrites ChaoSlots[] with the pre-level
			// values. We capture the correct values HERE (before that file re-read wipes them)
			// and store them in pendingRestore[]. ALW_Create_r fires after the garden save
			// file is read and re-applies the captured values to ChaoSlots[].
			for (int i = 0; i < 2; ++i)
			{
				pendingRestore[i].valid = false;
				bool eligible = CarriedChao[i].mode != ChaoLeashMode_Disabled &&
					CarriedChao[i].chaoSlotIndex >= 0 && CarriedChao[i].chaoSlotIndex < 24;
				if (eligible)
				{
					int slot = CarriedChao[i].chaoSlotIndex;
					pendingRestore[i].valid     = true;
					pendingRestore[i].slotIndex = slot;
					memcpy(pendingRestore[i].statLevels,    ChaoSlots[slot].data.StatLevels,   8);
					memcpy(pendingRestore[i].statPoints,    ChaoSlots[slot].data.StatPoints,   8 * sizeof(short));
					memcpy(pendingRestore[i].statFractions, &ChaoSlots[slot].data.SwimFraction, 8);

					if (DebugConsole)
					{
						printf("[P%d] LoadLevelInit (ChaoWorld): captured pending | slot=%d "
							"Swim=%d Fly=%d Run=%d Power=%d\n",
							i, slot,
							(unsigned char)pendingRestore[i].statLevels[ChaoStat_Swim],
							(unsigned char)pendingRestore[i].statLevels[ChaoStat_Fly],
							(unsigned char)pendingRestore[i].statLevels[ChaoStat_Run],
							(unsigned char)pendingRestore[i].statLevels[ChaoStat_Power]);
					}
				}
				else if (DebugConsole)
				{
					printf("[P%d] LoadLevelInit (ChaoWorld): no eligible Chao to capture\n", i);
				}
			}

			ClearChao(0);
			ClearChao(1);
		}

		else
		{
			ChaoConstructor_Level();

			// Stamina fills once here, on level entry, and is intentionally NOT
			// refilled again by LoadLevelManager_r (which runs on every respawn/
			// checkpoint) -- same rule as a Chao Race meter.
			for (int i = 0; i < 2; ++i)
			{
				if (CarriedChao[i].mode != ChaoLeashMode_Disabled)
				{
					CarriedChao[i].custom.stamina = StaminaMax;
					CarriedChao[i].custom.powerUpActive = false;
					CarriedChao[i].custom.powerUpTimer = 0;
					CarriedChao[i].custom.collectedCount = 0;
					CarriedChao[i].custom.ringSaveCount = 0;
					CarriedChao[i].physBaseCaptured = false;
				}
			}
		}
	}
}

// Load the chao itself at each load/restart
static void LoadLevelManager_r()
{
	LoadLevelManager_hook.Original();

	LevelGoalHit = false;

	if (CurrentLevel != LevelIDs_ChaoWorld && (CurrentLevel < 70 || CurrentLevel > 71))
	{
		if (CarriedChao[0].mode != ChaoLeashMode_Disabled)
		{
			LoadChaoLevel(0);
		}
		
		if (CarriedChao[1].mode != ChaoLeashMode_Disabled)
		{
			LoadChaoLevel(1);
		}
	}
	else if (CurrentLevel != LevelIDs_ChaoWorld)
	{
		// If we entered a menu or cutscene (not an action stage and not Chao World),
		// we must wipe the carried Chao so it doesn't persist inappropriately.
		// (Chao World is handled safely in LoadLevelInit_r to capture stats first).
		ClearChao(0);
		ClearChao(1);
	}
}

// Delete the chao files when the level is finished/exited
static void LoadLevelDestroy_r()
{
	if (CarriedChao && (CurrentLevel < 70 || CurrentLevel > 71))
	{
		// Sync live stats (which include vanilla drive pickups) back into our local buffer
		// before the level is destroyed and liveParam (pParamGC) is freed. This ensures
		// that if the player quits to Stage Select instead of the garden, the vanilla gains
		// are still preserved in our buffer and will be written to ChaoSlots below.
		for (int i = 0; i < 2; ++i)
		{
			if (CarriedChao[i].mode != ChaoLeashMode_Disabled && CarriedChao[i].data && CarriedChao[i].liveParam)
			{
				memcpy(CarriedChao[i].data->data.StatLevels, CarriedChao[i].liveParam->Lev, 8);
				memcpy(CarriedChao[i].data->data.StatPoints, CarriedChao[i].liveParam->Skill, 8 * sizeof(short));
				memcpy(&CarriedChao[i].data->data.SwimFraction, CarriedChao[i].liveParam->Exp, 8);
			}
		}

		FreeTexList((NJS_TEXLIST*)0x1366AE4);
		FreeTexList((NJS_TEXLIST*)0x13669FC);
		FreeTexList((NJS_TEXLIST*)0x1366AD4);
		FreeTexList((NJS_TEXLIST*)0x1366ACC);
		FreeTexList((NJS_TEXLIST*)0x1366AC4);
		FreeTexList((NJS_TEXLIST*)0x1366ADC);
		FreeTexList((NJS_TEXLIST*)0x1366AB4);
		FreeTexList((NJS_TEXLIST*)0x1366ABC);
	}

	LoadLevelDestroy_hook.Original();

	// Write any changes made during the level (e.g. auto-collected Drive stat gains)
	// back to the real, persistent ChaoSlots[] entry. Positioned AFTER Original()
	// this time (matching the pattern already working safely in LoadLevelInit_r) --
	// doing this BEFORE Original() previously caused the game to hang on launch.
	for (int i = 0; i < 2; ++i)
	{
		bool eligible = CarriedChao[i].mode != ChaoLeashMode_Disabled && CarriedChao[i].data &&
			CarriedChao[i].chaoSlotIndex >= 0 && CarriedChao[i].chaoSlotIndex < 24;

		if (DebugConsole)
		{
			printf("[P%d] LoadLevelDestroy: mode=%d data=%p slotIndex=%d eligible=%d target=%p sizeof(ChaoData)=%zu\n",
				i, (int)CarriedChao[i].mode, (void*)CarriedChao[i].data, CarriedChao[i].chaoSlotIndex, eligible,
				eligible ? (void*)&ChaoSlots[CarriedChao[i].chaoSlotIndex] : nullptr, sizeof(ChaoData));
		}

		if (eligible)
		{
			if (DebugConsole)
			{
				printf("[P%d] BEFORE memcpy: ChaoSlots[%d] Swim=%d(%d) Points=%d\n", i, CarriedChao[i].chaoSlotIndex,
					ChaoSlots[CarriedChao[i].chaoSlotIndex].data.StatLevels[ChaoStat_Swim],
					(unsigned char)ChaoSlots[CarriedChao[i].chaoSlotIndex].data.SwimFraction,
					ChaoSlots[CarriedChao[i].chaoSlotIndex].data.StatPoints[ChaoStat_Swim]);
				printf("[P%d] Source data:  CarriedChao Swim=%d(%d) Points=%d\n", i,
					CarriedChao[i].data->data.StatLevels[ChaoStat_Swim],
					(unsigned char)CarriedChao[i].data->data.SwimFraction,
					CarriedChao[i].data->data.StatPoints[ChaoStat_Swim]);
			}

			memcpy(&ChaoSlots[CarriedChao[i].chaoSlotIndex], CarriedChao[i].data, sizeof(ChaoData));

			if (DebugConsole)
			{
				printf("[P%d] AFTER memcpy:  ChaoSlots[%d] Swim=%d(%d) Points=%d\n", i, CarriedChao[i].chaoSlotIndex,
					ChaoSlots[CarriedChao[i].chaoSlotIndex].data.StatLevels[ChaoStat_Swim],
					(unsigned char)ChaoSlots[CarriedChao[i].chaoSlotIndex].data.SwimFraction,
					ChaoSlots[CarriedChao[i].chaoSlotIndex].data.StatPoints[ChaoStat_Swim]);
			}
		}
	}
}

// Select the chao when leaving a garden
static void __cdecl ChangeChaoStage_r(int area)
{
	if (area == 7)
	{
		for (int i = 0; i < 2; ++i)
		{
			if (CarriedChao[i].mode != ChaoLeashMode_Disabled)
			{
				continue;
			}

			auto pwp = MainCharObj2[i];

			if (!pwp || !pwp->HeldObject)
			{
				continue;
			}

			CHAOWK* data = (CHAOWK*)pwp->HeldObject->Data1.Chao;

			if (!data || !data->pParamGC)
			{
				continue;
			}

			// Loop through the chao slots to get if it's a valid chao
			for (int j = 0; j < 24; ++j)
			{
				if (&ChaoSlots[j].data == (ChaoDataBase*)data->pParamGC)
				{
					if (data->pParamGC->type != eCHAO_TYPE::Empty && data->pParamGC->type != eCHAO_TYPE::Egg)
					{
						CarriedChao[i].mode = ChaoLeashMode_Fly;
						CarriedChao[i].data = new ChaoData;
						memcpy(CarriedChao[i].data, &ChaoSlots[j], sizeof(ChaoData));
						CarriedChao[i].chaoSlotIndex = j;
						CarriedChao[i].custom.currentAnimation = -1;
					}
				}
			}
		}
	}

	ChangeChaoStage_hook.Original(area);
}

bool CheckCollisionWithChao(EntityData1* data, int* pnum)
{
	if (data && data->Collision &&
		data->Collision->CollidingObject && data->Collision->CollidingObject->Object &&
		data->Collision->CollidingObject->Object->MainSub == Chao_Main)
	{
		auto chao_data = (CHAOWK*)data->Collision->CollidingObject->Object->Data1.Chao;

		if (chao_data && chao_data->entity.NextAction == ChaoAct_Attack)
		{
			if (pnum) *pnum = chao_data->entity.Index;
			return true;
		}
	}

	return false;
}

// Both features below are grounded in real SA2ModLoader symbols (no guessed addresses):
// - DamagePlayer(EntityData1*, CharObj2Base*) @ 0x473800: the function that resolves a
//   hit against the player (ring loss, or death if RingCount is already 0).
// - RingCount[2] @ 0x174B028: live per-player ring count, directly readable/writable.
// - AddRings(char playerNum, int numRings) @ 0x44CE10: safely adds rings, incl. VFX/SFX.
//
// Ring Guardian: if the player is about to take a "no rings = death" hit, and the Chao
// still has a save available this level, the Chao hands over exactly one ring first --
// turning what would have been a death into an ordinary ring-loss hit.
//
// Swim stat (Defense): mitigates a percentage of whatever rings were actually lost on
// the hit, by refunding some of them right after DamagePlayer's original logic runs.

static void __cdecl RunObjectIndex_r(int index)
{
	if (IsMenuOpen() && index > 0)
	{
		return; // Freeze game objects while the menu is open (index 0 is system tasks, >0 is game)
	}
	RunObjectIndex_hook.Original(index);
}

int DamagePlayer_r(EntityData1* data1, CharObj2Base* data2)
{
	int playerid = data2->PlayerNum;

	if (playerid >= 0 && playerid < 8)
	{
		auto& leash = CarriedChao[playerid];

		if (leash.mode != ChaoLeashMode_Disabled && leash.data)
		{
			if (EnableRingGuardian && RingCount[playerid] == 0 &&
				leash.custom.ringSaveCount < RingSaveLimit)
			{
				AddRings((char)playerid, 1);
				++leash.custom.ringSaveCount;
				// TODO: once the twirl motion ID and give-item SFX are found (see
				// TODO_features.md), play them here on the Chao for feedback.
			}

			int ringsBefore = RingCount[playerid];
			int result = DamagePlayer_hook.Original(data1, data2);

			if (EnableRingDefense)
			{
				int ringsLost = ringsBefore - RingCount[playerid];

				if (ringsLost > 0)
				{
					int swimStat = min(99, (int)leash.data->data.StatLevels[ChaoStat_Swim]);
					int mitigated = (ringsLost * swimStat) / 200; // up to ~49% refunded at Swim 99

					if (mitigated > 0)
					{
						AddRings((char)playerid, mitigated);
					}
				}
			}

			return result;
		}
	}

	return DamagePlayer_hook.Original(data1, data2);
}

// --- Chaos Drive auto-collect ---
// ChaosDrive_Main (0x48EEF0) and the "pull toward a target" logic below are adapted
// from the published, working community mod "sa2b-chaosdrivemagnet" (which already
// reuses this exact function to move Chaos Drives toward a player). We reuse the
// same proven hook, but only pull once a player's Chao has already collected
// AutoCollectAfter drives, and we use the deletion transition to count pickups --
// no Cheat Engine / inventory-variable RE needed.
static Trampoline* ChaosDrive_Main_t = nullptr;

static float ChaosDrive_Distance(NJS_VECTOR* p1, NJS_VECTOR* p2)
{
	float x = p2->x - p1->x;
	float y = p2->y - p1->y;
	float z = p2->z - p1->z;
	float len = x * x + y * y + z * z;
	return len <= 0.0f ? 0.0f : sqrtf(len);
}

static void ChaosDrive_PullToward(NJS_VECTOR* target, NJS_VECTOR* drivepos, float speed)
{
	NJS_VECTOR normal;
	normal.x = target->x - drivepos->x;
	normal.y = target->y - drivepos->y;
	normal.z = target->z - drivepos->z;

	if (njUnitVector(&normal) != 0.0f)
	{
		drivepos->x += normal.x * speed;
		drivepos->y += normal.y * speed;
		drivepos->z += normal.z * speed;
	}
}

static void ConsumeChaosDrive(ChaoLeash& leash, EntityData1* data)
{
	++leash.custom.collectedCount;
	leash.custom.playTwirlNextFrame = true;

	static const ChaoStats driveColorToStat[4] = { ChaoStat_Swim, ChaoStat_Run, ChaoStat_Power, ChaoStat_Fly };

	if (leash.data && data->Index >= 0 && data->Index < 4)
	{
		ChaoStats stat = driveColorToStat[data->Index];

		char* fraction = nullptr;
		switch (stat)
		{
		case ChaoStat_Swim:  fraction = &leash.data->data.SwimFraction;  break;
		case ChaoStat_Fly:   fraction = &leash.data->data.FlyFraction;   break;
		case ChaoStat_Run:   fraction = &leash.data->data.RunFraction;   break;
		case ChaoStat_Power: fraction = &leash.data->data.PowerFraction; break;
		default: break;
		}

		if (fraction)
		{
			int gain = (int)(DriveStatGainPercent * 100.0f);
			int newFraction = (unsigned char)(*fraction) + gain;

			int levelsGained = 0;
			while (newFraction >= 100 && leash.data->data.StatLevels[stat] < 99)
			{
				newFraction -= 100;
				++leash.data->data.StatLevels[stat];
				++levelsGained;
			}

			if (leash.data->data.StatLevels[stat] >= 99)
				newFraction = min(newFraction, 99);

			*fraction = (char)newFraction;

			if (levelsGained > 0)
			{
				int grade = leash.data->data.StatGrades[stat];
				int pointsGained = levelsGained * (10 + grade * 4);

				unsigned short uPoints = (unsigned short)leash.data->data.StatPoints[stat];
				if (uPoints + pointsGained > 65535)
					uPoints = 65535;
				else
					uPoints += pointsGained;

				leash.data->data.StatPoints[stat] = (short)uPoints;
			}

			CHAO_PARAM_GC* live = leash.liveParam;
			if (live)
			{
				int liveNewFraction = (unsigned char)live->Exp[stat] + gain;
				int liveLevelsGained = 0;

				while (liveNewFraction >= 100 && live->Lev[stat] < 99)
				{
					liveNewFraction -= 100;
					++live->Lev[stat];
					++liveLevelsGained;
				}

				if (live->Lev[stat] >= 99)
					liveNewFraction = min(liveNewFraction, 99);

				live->Exp[stat] = (Sint8)liveNewFraction;

				if (liveLevelsGained > 0)
				{
					int grade = leash.data->data.StatGrades[stat];
					int pointsGained = liveLevelsGained * (10 + grade * 4);

					unsigned short uLivePoints = (unsigned short)live->Skill[stat];
					if (uLivePoints + pointsGained > 65535)
						uLivePoints = 65535;
					else
						uLivePoints += pointsGained;

					live->Skill[stat] = (short)uLivePoints;
				}
			}
		}
	}
}

static void __cdecl ChaosDrive_Main_r(ObjectMaster* obj)
{
	auto data = obj->Data1.Entity;
	bool isDeleting = (obj->MainSub == DeleteObject_);

	if (!isDeleting && AutoCollectDrives)
	{
		// 1. Check if this drive is CURRENTLY the pending one being held by a Chao
		for (int i = 0; i < 2; ++i)
		{
			auto& leash = CarriedChao[i];

			if (leash.mode != ChaoLeashMode_Disabled && leash.custom.pendingChaosDrive == obj)
			{
				// Hover above the Chao's head
				data->Position.x = leash.custom.chaoPosition.x;
				data->Position.y = leash.custom.chaoPosition.y + 12.0f;
				data->Position.z = leash.custom.chaoPosition.z;

				// Wait for input
				float distToPlayer = 0.0f;
				if (MainCharObj1[i])
				{
					distToPlayer = ChaosDrive_Distance(&leash.custom.chaoPosition, &MainCharObj1[i]->Position);
				}

				if (Controllers[i].press & Buttons_Right) // YES - Consume
				{
					leash.custom.pendingChaosDrive = nullptr;
					leash.custom.clearIconNextFrame = true;
					ConsumeChaosDrive(leash, data);

					PlaySoundProbably(32781, 0, 0, 0); // Pickup sound
					obj->MainSub = DeleteObject_;
				}
				else if ((Controllers[i].press & Buttons_Left) || distToPlayer > 500.0f) // NO - Reject or walked away
				{
					leash.custom.pendingChaosDrive = nullptr;
					leash.custom.clearIconNextFrame = true;
					
					// Teleport to player ONLY if explicitly rejected via button
					if ((Controllers[i].press & Buttons_Left) && MainCharObj1[i])
					{
						data->Position = MainCharObj1[i]->Position; 
					}
					
					data->Status |= 0x1000; // Custom flag: Rejected
					data->Action = 0; // Restore to normal state
				}

				return; // Block native behavior while held
			}
		}

		// 2. Regular magnet and collection logic for free-floating drives
		if (data->Action == 0 && !(data->Status & 0x1000))
		{
			for (int i = 0; i < 2; ++i)
			{
				auto& leash = CarriedChao[i];

				if (leash.mode == ChaoLeashMode_Disabled || leash.custom.collectedCount < AutoCollectAfter)
				{
					continue;
				}

				if (leash.custom.pendingChaosDrive != nullptr)
				{
					continue; // Chao is already busy deciding on another drive
				}

				NJS_VECTOR chaoTarget = { leash.custom.chaoPosition.x, leash.custom.chaoPosition.y, leash.custom.chaoPosition.z };
				float dist = ChaosDrive_Distance(&data->Position, &chaoTarget);

				if (dist < 40.0f)
				{
					if (AskToConsumeDrives)
					{
						leash.custom.pendingChaosDrive = obj;
						data->Action = 99; // Enter custom held state
						return;
					}
					else
					{
						// Instantly consume
						ConsumeChaosDrive(leash, data);
						PlaySoundProbably(32781, 0, 0, 0); // Pickup sound
						obj->MainSub = DeleteObject_;
						break;
					}
				}
				else if (dist < 300.0f)
				{
					float speed = max(2.0f, min(10.0f, dist * 0.1f));
					ChaosDrive_PullToward(&chaoTarget, &data->Position, speed);
				}
			}
		}
	}

	TRAMPOLINE(ChaosDrive_Main)(obj);
}

BOOL EnemyCheckDamage_r(EntityData1* data, EnemyData* edata)
{
	int pnum = -1;

	if (CheckCollisionWithChao(data, &pnum))
	{
		bool hits = true;

		// Manual attacks (ChaoAttackButton) always connect. Automatic/AI-triggered
		// attacks connect based on the Power stat (Strength/Knockback): a weak Chao
		// might swing and miss on its own.
		if (pnum >= 0 && pnum < 8 && !CarriedChao[pnum].custom.manualAttack && CurrentChaoData)
		{
			int powerStat = min(99, (int)CurrentChaoData->pParamGC->Lev[ChaoStat_Power]);
			hits = (rand() % 100) < (20 + powerStat);
		}

		if (hits)
		{
			edata->flag |= 0x1000u;
			edata->buyoscale = *(Float*)0xA3D28C;
			return true;
		}
	}

	return EnemyCheckDamage_hook.Original(data, edata);
}

void ItemBoxCollision_r(ObjectMaster* obj)
{
	int pnum;
	if (CheckCollisionWithChao(obj->Data1.Entity, &pnum))
	{
		auto data = obj->Data1.Entity;
		DisplayItemBoxItem(pnum, ItemBox_Items[(int)obj->UnknownA_ptr].Texture);
		ItemBox_Items[(int)obj->UnknownA_ptr].Code(obj, pnum);
		data->Status |= 0x4;
		data->Action = 3;

		NJS_POINT3 pos = { data->Position.x, data->Position.y + 7.5f, data->Position.z };
		NJS_POINT3 spd = { 0.0f, 0.1f, 0.0f };
		CreateItemBoxSmoke(&pos, &spd, 6.0f);

		PlaySoundProbably(32781, 0, 0, 0);

		if (obj->SETData)
		{
			obj->SETData->Flags |= 0x4;
		}
		
		if (data->NextAction && obj->Parent && obj->Parent->SETData)
		{
			obj->Parent->SETData->Flags |= 0x4;
		}
	}

	ItemBoxCollision_hook.Original(obj);
}

void ItemBoxAirExec_r(ObjectMaster* obj)
{
	auto data = obj->Data1.Entity;

	if (data->Action == 2)
	{
		int pnum;
		if (CheckCollisionWithChao(obj->Data1.Entity, &pnum))
		{
			DisplayItemBoxItem(pnum, ItemBox_Items[data->Index].Texture);
			ItemBox_Items[data->Index].Code(obj, pnum);
			data->Status |= 0x4;
			data->Action = 3;

			NJS_POINT3 spd = { 0.0f, 0.1f, 0.0f };
			CreateItemBoxSmoke(&data->Position, &spd, 6.0f);

			PlaySoundProbably(32781, 0, 0, 0);

			if (obj->SETData)
			{
				obj->SETData->Flags |= 0x4;
			}

			if (data->NextAction && obj->Parent && obj->Parent->SETData)
			{
				obj->Parent->SETData->Flags |= 0x4;
			}
		}
	}
	
	ItemBoxAirExec_hook.Original(obj);
}

BOOL __cdecl AL_GetRandomAttrPos_r(void* buf, NJS_POINT3* pos, int num)
{
	if (CurrentLevel == LevelIDs_ChaoWorld || CurrentChaoData == nullptr)
	{
		return AL_GetRandomAttrPos_hook.Original(buf, pos, num);
	}
	else
	{
		*pos = MainCharObj1[CurrentChaoData->entity.Index]->Position;

		pos->x += njCos(rand() % 0x10000) * (njRandom() * 100.0f);
		pos->z += njSin(rand() % 0x10000) * (njRandom() * 100.0f);

		return TRUE;
	}
}

extern "C"
{
	__declspec(dllexport) void Init(const char* path, const HelperFunctions& helperFunctions)
	{
		HelperFunctionsGlobal = helperFunctions;
		ModConfigPath = std::string(path) + "\\config.ini";

		const IniFile* config = new IniFile(ModConfigPath);
		ChaoAssist = config->getBool("Functionalities", "EnableChaoAssist", false);

		EnableManualAttack = config->getBool("Functionalities", "EnableManualAttack", true);
		EnableManualPowerUp = config->getBool("Functionalities", "EnableManualPowerUp", true);


		StaminaMax = config->getFloat("Stamina", "Max", 100.0f);
		AttackStaminaCost = config->getFloat("Stamina", "AttackCost", 5.0f);
		PowerUpStaminaCostPerSec = config->getFloat("Stamina", "PowerUpCostPerSec", 20.0f);

		PowerUpBoostPercent = config->getFloat("PowerUp", "BoostPercent", 15.0f);
		PowerUpMaxBoostPercent = config->getFloat("PowerUp", "MaxBoostPercent", 50.0f);
		PowerUpDurationFrames = (uint16_t)config->getInt("PowerUp", "GraceFrames", 60);

		AutoCollectAfter = (uint16_t)config->getInt("AutoCollect", "After", 10);
		AutoCollectDrives = config->getBool("AutoCollect", "Drives", true);
		AskToConsumeDrives = config->getBool("AutoCollect", "AskToConsumeDrives", true);
		AutoCollectAnimals = config->getBool("AutoCollect", "Animals", true);

		MinMoodToHelp = config->getInt("Assist", "MinMoodToHelp", -50);
		MaxHungerToHelp = config->getInt("Assist", "MaxHungerToHelp", 200);
		EnableMoodGating = config->getBool("Assist", "EnableMoodGating", false);
		DebugConsole = config->getBool("Debug", "Console", false);

		EnableRingGuardian = config->getBool("Rings", "EnableRingGuardian", true);
		EnableRingDefense = config->getBool("Rings", "EnableRingDefense", true);
		RingSaveLimit = config->getInt("Rings", "RingSaveLimit", 5);

		EnableAttackTelegraph = config->getBool("Attack", "EnableTelegraph", true);
		AttackTelegraphFrames = (uint16_t)config->getInt("Attack", "TelegraphFrames", 20);
		AttackTelegraphIconType = config->getInt("Attack", "AttackTelegraphIconType", 1);
		CaptureSequenceStepFrames = (uint16_t)config->getInt("AutoCollect", "CaptureSequenceStepFrames", 15);
		DriveStatGainPercent = config->getFloat("AutoCollect", "DriveStatGainPercent", 0.20f);

		delete config;

		if (DebugConsole)
		{
			AllocConsole();
			FILE* f;
			freopen_s(&f, "CONOUT$", "w", stdout);
			printf("[sa2b-chao-partner] Debug console attached.\n");
			printf("AttackButton=X (Buttons_X), PowerUpButton=Y (Buttons_Y, hold)\n");
		}

		LoadLevelInit_hook.Hook(LoadLevelInit_r);
		LoadLevelManager_hook.Hook(LoadLevelManager_r);
		LoadLevelDestroy_hook.Hook(LoadLevelDestroy_r);
		ChangeChaoStage_hook.Hook(ChangeChaoStage_r);
		RunObjectIndex_hook.Hook(RunObjectIndex_r);
		EnemyCheckDamage_hook.Hook(EnemyCheckDamage_r);
		DamagePlayer_hook.Hook(DamagePlayer_r);
		ChaosDrive_Main_t = new Trampoline(0x48EEF0, 0x48EEF5, ChaosDrive_Main_r);
		ItemBoxCollision_hook.Hook(ItemBoxCollision_r);
		ItemBoxAirExec_hook.Hook(ItemBoxAirExec_r);
		AL_GetRandomAttrPos_hook.Hook(AL_GetRandomAttrPos_r);

		startGoalExec_hook.Hook(startGoalExec_r);
		execTotalBossScore_hook.Hook(execTotalBossScore_r);

		ALW_Create_hook.Hook(ALW_Create_r);

		Chao_Init();
		PatchWaterDetection();

		#ifndef NDEBUG
		CarriedChao[0].data = new ChaoData();
		CarriedChao[0].data->data.Type = ChaoType_Child;
		CarriedChao[0].data->data.StatLevels[ChaoStat_Stamina] = 99;
		CarriedChao[0].data->data.StatLevels[ChaoStat_Fly] = 99;
		CarriedChao[0].data->data.StatLevels[ChaoStat_Run] = 99;
		CarriedChao[0].data->data.StatLevels[ChaoStat_Power] = 99;
		CarriedChao[0].mode = ChaoLeashMode_Fly;
		CarriedChao[0].chaoSlotIndex = -1; // not a real save slot -- never write this back to ChaoSlots
		CarriedChao[0].custom.currentAnimation = -1;
		#endif

		// Compatibility with Chao World Extended
		auto cwe = GetModuleHandle(L"CWE");
		if (cwe != nullptr)
		{
			ChaoConstructor_CWE = (void(*)())GetProcAddress(cwe, "ChaoMain_Constructor_Hook");
		}
	}

	__declspec(dllexport) void OnFrame()
	{
		Menu_OnFrame();
	}

	__declspec(dllexport) ModInfo SA2ModInfo = { ModLoaderVer };
}
