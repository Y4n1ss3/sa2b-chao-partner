#include "stdafx.h"
#include <cstdio>
#include "SA2ModLoader.h"
#include "FunctionHook.h"
#include "common.h"
#include "utils.h"
#include "chao.h"

FunctionHook<void, ObjectMaster*> Chao_Main_hook(0x54FE20);

Buttons ChaoAttackButton = Buttons_X;  // safe on any XInput pad (was Buttons_Z, which has no physical XInput equivalent)
Buttons ChaoPowerUpButton = Buttons_Y; // confirmed to exist in SA2Enums.h, safe on any XInput pad

CHAOWK* CurrentChaoData = nullptr;

static void SetChaoAnimation(ObjectMaster* obj, CustomData* custom, int anim);

static void Chao_MoveToTarget(CHAOWK* chaowp, NJS_POINT3* targetPos, Float speed, bool isFlying, bool playerInAir = false)
{
	chaowp->entity.Position.x += (targetPos->x - chaowp->entity.Position.x) * speed;
	chaowp->entity.Position.z += (targetPos->z - chaowp->entity.Position.z) * speed;

	if (!isFlying && !playerInAir)
	{
		Rotation rot;
		
		// Start raycast from 20 units above the HIGHER of the two points (Chao's current Y or the Target's Y).
		// This guarantees we start ABOVE the slope, even if the slope is very steep.
		float startY = max(chaowp->entity.Position.y, targetPos->y) + 20.0f;
		float groundY = (float)GetGroundHeight(chaowp->entity.Position.x, startY, chaowp->entity.Position.z, &rot);
		
		// To prevent teleporting onto bridges, the found ground MUST be very close to the Chao's current physical height.
		if (groundY > -10000.0f && std::abs(groundY - chaowp->entity.Position.y) < 25.0f)
		{
			// Safely contour exactly to the ground beneath us
			chaowp->entity.Position.y += (groundY - chaowp->entity.Position.y) * 0.5f; 
		}
		else
		{
			// Fallback to targetPos if ground is missing (e.g. falling off a ledge)
			chaowp->entity.Position.y += (targetPos->y - chaowp->entity.Position.y) * 0.2f;
		}
	}
	else
	{
		chaowp->entity.Position.y += (targetPos->y - chaowp->entity.Position.y) * speed;
	}

	chaowp->entity.Rotation.y = GetYawAngleToPoint(&chaowp->entity.Position, targetPos);
}

static float Chao_GetFlightSpeed(CHAOWK* chaowp)
{
	return 0.1f + (min((float)(chaowp->pParamGC->Lev[ChaoStat_Fly]), 100.0f) / 500.0f);
}

static float Chao_GetAttackRange(CHAOWK* chaowp)
{
	return max(200.0f, min(500.0f, (float)chaowp->pParamGC->Lev[ChaoStat_Stamina] * 7.0f));
}

// Mood = happiness, Hunger = belly. Below/above the configured thresholds, the Chao
// stops helping entirely (per design: "the lower Mood/higher Hunger, the less likely
// your Chao will help you").
static bool Chao_MoodAllowsHelp(CHAOWK* chaowp)
{
	auto param = chaowp->pParamGC;
	return param->emotion.Mood[EM_MD_PLEASURE] >= MinMoodToHelp &&
	       param->emotion.State[EM_ST_HUNGER] <= MaxHungerToHelp;
}

static bool Chao_HasStamina(CustomData* custom, float cost)
{
	return custom->stamina >= cost;
}

static void Chao_DrainStamina(CustomData* custom, float cost)
{
	custom->stamina = max(0.0f, custom->stamina - cost);
}

static bool Chao_AttackCondition(CHAOWK* chaowp, CustomData* custom, int playerid)
{
	auto param = chaowp->pParamGC;

	if (EnableMoodGating && !Chao_MoodAllowsHelp(chaowp))
	{
		return false;
	}

	// Manual attack: player-triggered via ChaoAttackButton, always resolves as a hit
	// (guaranteed damage is applied in EnemyCheckDamage_r via custom->manualAttack),
	// and costs Stamina.
	if (Controllers[playerid].press & ChaoAttackButton)
	{
		if (DebugConsole)
		{
			printf("[P%d] Attack button pressed. EnableManualAttack=%d noAttackTimer=%d stamina=%.1f moodOK=%d\n",
				playerid, EnableManualAttack, custom->noAttackTimer, custom->stamina, Chao_MoodAllowsHelp(chaowp));
		}

		if (EnableManualAttack && custom->noAttackTimer == 0 &&
			Chao_HasStamina(custom, AttackStaminaCost))
		{
			custom->noAttackTimer = 30;
			Chao_DrainStamina(custom, AttackStaminaCost);
			custom->manualAttack = true;
			return true;
		}
	}

	// Automatic attack: frequency scales with the Run stat (Speed/Attack Frequency),
	// whether it actually damages the enemy is resolved separately via the Power stat
	// (see EnemyCheckDamage_r). Free of Stamina cost -- it's the Chao acting on its own.
	if (ChaoAssist && custom->noAutoAttackTimer == 0)
	{
		int runStat = min(99, (int)param->Lev[ChaoStat_Run]);
		int chance = max(5, min(150, runStat + param->emotion.Mood[EM_MD_PLEASURE] / 4));

		if (rand() % 500 < chance)
		{
			custom->noAutoAttackTimer = 60 + std::abs(min(0, param->emotion.IllState[EM_ILL_COLD])) + param->emotion.State[EM_ST_HUNGER] / 50;
			custom->manualAttack = false;
			return true;
		}
	}

	return false;
}

// eAL_MOTION::HATENA_HATE == 2 (SA2Enums.h) -- the Chao's "thinking / question mark"
// pose, confirmed to be a valid raw motion ID for AL_SetMotionLink because index 130
// in the same enum (TOBU, "to fly") matches the flying motion ID already used above.
static const int MOTION_HATENA_HATE = 2;

// Safe range for AL_ICON.NextType (the head-bubble icon system) -- an out-of-range
// value crashes the game by making the native icon-draw code read out-of-bounds.
static const short ICON_TYPE_MIN = 0;
static const short ICON_TYPE_MAX = 20;

static void Chao_CheckAttack(CHAOWK* chaowp, ChaoLeash* leash, EntityData1* player, CharObj2Base* co2, ObjectMaster* obj)
{
	// BUGFIX: this used to be gated behind `if (ChaoAssist)`, which is the AUTO-attack
	// toggle -- that silently blocked the manual attack button too whenever auto-attack
	// was disabled (the default). Manual and auto attack are independent features;
	// Chao_AttackCondition already checks EnableManualAttack/ChaoAssist separately for
	// each path, so this outer gate should only skip work if BOTH are off.
	if (!EnableManualAttack && !ChaoAssist)
	{
		return;
	}

	auto& custom = leash->custom;

	if (custom.attackTelegraphTimer > 0)
	{
		--custom.attackTelegraphTimer;

		if (custom.attackTelegraphTimer == 0)
		{
			chaowp->entity.NextAction = ChaoAct_Attack;
		}

		return;
	}

	auto range = Chao_GetAttackRange(chaowp);
	auto target = GetClosestAttack(&chaowp->entity.Position, range, co2->PlayerNum);

	if (DebugConsole && (Controllers[co2->PlayerNum].press & ChaoAttackButton))
	{
		printf("[P%d] Attack button pressed. range=%.1f target=%p NextAction=%d Status=%08X\n",
			co2->PlayerNum, range, (void*)target, chaowp->entity.NextAction, chaowp->entity.Status);
	}

	if (target && Chao_AttackCondition(chaowp, &custom, co2->PlayerNum))
	{
		custom.target = target;

		if (EnableAttackTelegraph && AttackTelegraphFrames > 0)
		{
			// Don't attack yet -- flag the "?" pose first, commit next time this
			// function runs (see the block above), once the timer elapses.
			custom.attackTelegraphTimer = AttackTelegraphFrames;
			SetChaoAnimation(obj, &custom, MOTION_HATENA_HATE);

			if (AttackTelegraphIconType >= ICON_TYPE_MIN && AttackTelegraphIconType <= ICON_TYPE_MAX)
			{
				chaowp->Icon.NextType = (short)AttackTelegraphIconType;
				chaowp->Icon.NextTimer = AttackTelegraphFrames;
			}
		}
		else
		{
			chaowp->entity.NextAction = ChaoAct_Attack;
		}
	}
}

static NJS_POINT3 GetFollowPoint(EntityData1* player, CharObj2Base* co2, bool isFlying)
{
	NJS_POINT3 dir;

	if (isFlying)
	{
		dir = { -6, 7, 5 };
		if (co2->CharID == Characters_Eggman) dir = { -10, 14, 7 };
		else if (co2->CharID == Characters_MechEggman || co2->CharID == Characters_MechTails) dir = { -8, 16, 11 };
		else if (co2->CharID == Characters_Knuckles || co2->CharID == Characters_Rouge)
		{
			if (player->Action == Action_Climb || player->Action == Action_DigOnWall ||
				player->Action == Action_DigFailOnWall || player->Action == Action_DigFinishOnWall)
			{
				dir = { 2.0f, 11.0f, 4.0f };
			}
		}
	}
	else
	{
		dir = { -6, 0, 5 };
		if (co2->CharID == Characters_Eggman) dir = { -10, 0, 7 };
		else if (co2->CharID == Characters_MechEggman || co2->CharID == Characters_MechTails) dir = { -8, 0, 11 };
		else if (co2->CharID == Characters_Knuckles || co2->CharID == Characters_Rouge)
		{
			if (player->Action == Action_Climb || player->Action == Action_DigOnWall ||
				player->Action == Action_DigFailOnWall || player->Action == Action_DigFinishOnWall)
			{
				dir = { 2.0f, 0.0f, 4.0f };
			}
		}
	}

	NJS_POINT3 dest = GetPointToFollow(&player->Position, &dir, &player->Rotation);

	return dest;
}

static void SetChaoAnimation(ObjectMaster* obj, CustomData* custom, int anim)
{
	if (custom->captureSequenceStep == 0 && custom->currentAnimation != anim)
	{
		custom->currentAnimation = anim;
		AL_SetMotionLink(obj, anim);
	}
}

static void ChaoAttack(CHAOWK* chaowp, EntityData1* player, CharObj2Base* co2, CustomData* custom, ObjectMaster* obj, bool isFlying)
{
	auto target = GetClosestAttack(&chaowp->entity.Position, Chao_GetAttackRange(chaowp), co2->PlayerNum);
	auto dist = GetDistance(&chaowp->entity.Position, &player->Position);

	if (target == custom->target && dist < Chao_GetAttackRange(chaowp))
	{
		auto target_pos = GetEntityCenter(target);
		Chao_MoveToTarget(chaowp, &target_pos, Chao_GetFlightSpeed(chaowp), isFlying, !(player->Status & 1));
		if (!isFlying) SetChaoAnimation(obj, custom, (int)eAL_MOTION::HASIRU_HIROGE); // Run
	}
	else
	{
		chaowp->entity.NextAction = ChaoAct_FollowPlayer;
	}
}

static void FollowPlayer(CHAOWK* chaowp, EntityData1* player, CharObj2Base* co2, CustomData* custom, ObjectMaster* obj, bool isFlying)
{
	NJS_POINT3 dest = GetFollowPoint(player, co2, isFlying);

	bool playerInAir = !(player->Status & 1);
	
	Chao_MoveToTarget(chaowp, &dest, Chao_GetFlightSpeed(chaowp), isFlying, playerInAir);

	if (!isFlying && custom->attackTelegraphTimer == 0)
	{
		bool isBoarding = (player->Action == Action_Board || player->Action == Action_BoardJump || player->Action == Action_BoardTrick || player->Action == Action_BoardBump || player->Action == Action_Swim);
		if (isBoarding)
		{
			// Keep Chao upright during surf phase so it doesn't clip into the ground when Sonic leans on his board
			chaowp->entity.Rotation.x = AdjustAngle(chaowp->entity.Rotation.x, 0, 0x1000);
			chaowp->entity.Rotation.z = AdjustAngle(chaowp->entity.Rotation.z, 0, 0x1000);
		}
		else
		{
			// Match the player's pitch and roll so the Chao can run down walls and through loops!
			chaowp->entity.Rotation.x = AdjustAngle(chaowp->entity.Rotation.x, player->Rotation.x, 0x1000);
			chaowp->entity.Rotation.z = AdjustAngle(chaowp->entity.Rotation.z, player->Rotation.z, 0x1000);
		}
	}
	else
	{
		// Flying Chao always stays upright
		chaowp->entity.Rotation.x = AdjustAngle(chaowp->entity.Rotation.x, 0, 0x800);
		chaowp->entity.Rotation.z = AdjustAngle(chaowp->entity.Rotation.z, 0, 0x800);
	}

	bool isTricking = (player->Action == Action_Trick || player->Action == Action_BoardTrick || player->Action == Action_RailTrick);

	if (!isFlying && custom->attackTelegraphTimer == 0) 
	{
		if (isTricking)
			SetChaoAnimation(obj, custom, (int)eAL_MOTION::CAPTURE_KURUN);
		else if (playerInAir)
			SetChaoAnimation(obj, custom, (int)eAL_MOTION::JUMP_UP); // Jump!
		else
			SetChaoAnimation(obj, custom, (int)eAL_MOTION::HASIRU_HIROGE); // Run
	}

	if (njScalor(&co2->Speed) == 0 && GetDistance(&chaowp->entity.Position, &dest) < (isFlying ? 5.0f : 15.0f))
	{
		chaowp->entity.NextAction = ChaoAct_IdlePlayer;
	}
}

static void IdlePlayer(CHAOWK* chaowp, EntityData1* player, CharObj2Base* co2, CustomData* custom, ObjectMaster* obj, bool isFlying)
{
	NJS_POINT3 dest = GetFollowPoint(player, co2, isFlying);

	if (GetDistance(&custom->pre, &dest) > (isFlying ? 3.0f : 30.0f))
	{
		chaowp->entity.NextAction = ChaoAct_FollowPlayer;
	}

	bool playerInAir = !(player->Status & 1);

	if (!isFlying && !playerInAir) 
	{
		Rotation rot;
		// Start a short raycast from just above its current position (or target position if climbing a steep slope)
		float startY = max(custom->pre.y, dest.y) + 20.0f;
		float groundY = (float)GetGroundHeight(custom->pre.x, startY, custom->pre.z, &rot);
		
		// Accept the ground if it's close to where we currently are
		if (groundY > -10000.0f && std::abs(groundY - custom->pre.y) < 25.0f)
		{
			custom->pre.y += (groundY - custom->pre.y) * 0.4f; // smoothly hug ground
		}
		else
		{
			// If we can't find the ground right under the Chao (or we just switched from Fly and are too high),
			// drift towards the mathematical guess (dest.y) until we get close enough for the raycast to catch!
			custom->pre.y += (dest.y - custom->pre.y) * 0.2f;
		}
	}

	if (!isFlying)
	{
		int ang = GetYawAngleToPoint(&chaowp->entity.Position, &player->Position);
		chaowp->entity.Rotation.y = AdjustAngle(chaowp->entity.Rotation.y, ang, 0x200);
	}
	
	bool isBoarding = (player->Action == Action_Board || player->Action == Action_BoardJump || player->Action == Action_BoardTrick || player->Action == Action_BoardBump || player->Action == Action_Swim);
	if (isBoarding && !isFlying)
	{
		chaowp->entity.Rotation.x = AdjustAngle(chaowp->entity.Rotation.x, 0, 0x1000);
		chaowp->entity.Rotation.z = AdjustAngle(chaowp->entity.Rotation.z, 0, 0x1000);
	}
	else if (!isFlying)
	{
		// Match the player's pitch and roll so it stands properly on walls/loops
		chaowp->entity.Rotation.x = AdjustAngle(chaowp->entity.Rotation.x, player->Rotation.x, 0x1000);
		chaowp->entity.Rotation.z = AdjustAngle(chaowp->entity.Rotation.z, player->Rotation.z, 0x1000);
	}
	else
	{
		chaowp->entity.Rotation.x = AdjustAngle(chaowp->entity.Rotation.x, 0, 0x800);
		chaowp->entity.Rotation.z = AdjustAngle(chaowp->entity.Rotation.z, 0, 0x800);
	}
	
	chaowp->entity.Position = LerpPosition(&chaowp->entity.Position, &custom->pre, 0.1f);
	if (!isFlying) 
	{
		chaowp->entity.Position.y += (custom->pre.y - chaowp->entity.Position.y) * 0.4f; // Drop faster
		SetChaoAnimation(obj, custom, (int)eAL_MOTION::STAND); // Stand
	}
	else
	{
		chaowp->entity.Rotation.y += 0x100;
		dest.x = custom->pre.x - njCos(-chaowp->entity.Rotation.y) * 1.0f;
		dest.y = custom->pre.y;
		dest.z = custom->pre.z - njSin(-chaowp->entity.Rotation.y) * 1.0f;
		chaowp->entity.Position = LerpPosition(&chaowp->entity.Position, &dest, 0.1f);
		SetChaoAnimation(obj, custom, (int)eAL_MOTION::TOBU); // Fly
	}
}

// Hold ChaoPowerUpButton to activate a capped, temporary stat buff on the player
// (applied in mod.cpp's ApplyChaoPowerUp), draining Stamina continuously while held.
// Releasing early keeps whatever buff duration is left (PowerUpDurationFrames) as a
// short grace window, similar to a Speed Up item box.
static void Chao_UpdatePowerUpButton(CustomData* custom, int playerid)
{
	if (!EnableManualPowerUp)
	{
		custom->powerUpActive = false;
		return;
	}

	// PDS_PERIPHERAL (SA2Structs.h) uses the classic Sega PDS convention:
	// .press = pressed this frame (edge), .on = currently held down (state),
	// .release = released this frame (edge). Confirmed via SA2ModLoader source.
	bool holding = (Controllers[playerid].on & ChaoPowerUpButton) != 0;
	float costPerFrame = PowerUpStaminaCostPerSec / 60.0f;

	if (holding && Chao_HasStamina(custom, costPerFrame))
	{
		custom->powerUpActive = true;
		custom->powerUpTimer = PowerUpDurationFrames;
		Chao_DrainStamina(custom, costPerFrame);
	}
	else if (custom->powerUpTimer > 0)
	{
		--custom->powerUpTimer;
		custom->powerUpActive = custom->powerUpTimer > 0;
	}
	else
	{
		custom->powerUpActive = false;
	}
}

// Prints Stamina/Power Up/button state to the debug console (if enabled), once every
// 30 frames (~0.5s). On the very first call in each level, also runs a one-shot full
// scan of all 24 ChaoSlots[] to:
//   1. See which slots contain real Chao data (non-garbage name bytes).
//   2. Check if ANY slot's &data == pParamGC (confirming ChaoSlots[] is the right array).
//   3. Verify whether pParamGC even falls within the ChaoSlots[] memory range.
// If no slot matches and pParamGC is outside the range, ChaoSlots[] is the wrong array
// and the real persistent data lives somewhere else -- making our memcpy writes useless.
static void Chao_DebugTick(CustomData* custom, int playerid, int chaoSlotIndex, CHAOWK* chaowp)
{
	if (!DebugConsole || (FrameCountIngame % 30) != 0) return;

	printf("[P%d] Stamina=%.1f PowerUpActive=%d PowerUpTimer=%d | raw.press=%08X raw.on=%08X",
		playerid, custom->stamina, custom->powerUpActive, custom->powerUpTimer,
		Controllers[playerid].press, Controllers[playerid].on);

	// Continuous live watch of the targeted ChaoSlots[] entry (or liveParam if available).
	if (chaoSlotIndex >= 0 && chaoSlotIndex < 24)
	{
		if (chaowp && chaowp->pParamGC)
		{
			CHAO_PARAM_GC* live = (CHAO_PARAM_GC*)chaowp->pParamGC;
			printf(" | liveParam Swim=%d(%d) Fly=%d(%d) Run=%d(%d) Power=%d(%d)",
				live->Lev[ChaoStat_Swim], (unsigned char)live->Exp[ChaoStat_Swim],
				live->Lev[ChaoStat_Fly], (unsigned char)live->Exp[ChaoStat_Fly],
				live->Lev[ChaoStat_Run], (unsigned char)live->Exp[ChaoStat_Run],
				live->Lev[ChaoStat_Power], (unsigned char)live->Exp[ChaoStat_Power]);
		}
		else
		{
			printf(" | ChaoSlots[%d] Swim=%d(%d) Fly=%d(%d) Run=%d(%d) Power=%d(%d)",
				chaoSlotIndex,
				ChaoSlots[chaoSlotIndex].data.StatLevels[ChaoStat_Swim], (unsigned char)ChaoSlots[chaoSlotIndex].data.SwimFraction,
				ChaoSlots[chaoSlotIndex].data.StatLevels[ChaoStat_Fly], (unsigned char)ChaoSlots[chaoSlotIndex].data.FlyFraction,
				ChaoSlots[chaoSlotIndex].data.StatLevels[ChaoStat_Run], (unsigned char)ChaoSlots[chaoSlotIndex].data.RunFraction,
				ChaoSlots[chaoSlotIndex].data.StatLevels[ChaoStat_Power], (unsigned char)ChaoSlots[chaoSlotIndex].data.PowerFraction);
		}

		//   ChaoSlots[j].data.Name : bytes at the address we memcpy into
		//   pParamGC               : the live working copy the game uses in-level (expected to differ)
		const char* slotName = ChaoSlots[chaoSlotIndex].data.Name;
		printf(" | Name[%d]=", chaoSlotIndex);
		for (int b = 0; b < 7 && slotName[b] != '\0'; ++b)
			printf("%02X ", (unsigned char)slotName[b]);
		printf("('%s')", slotName);
		printf(" | &ChaoSlots[%d]=%p pParamGC=%p match=%d",
			chaoSlotIndex,
			(void*)&ChaoSlots[chaoSlotIndex],
			(void*)(chaowp ? chaowp->pParamGC : nullptr),
			chaowp && (ChaoDataBase*)chaowp->pParamGC == &ChaoSlots[chaoSlotIndex].data);
	}

	printf("\n");

	// --- One-shot full ChaoSlots[] scan on first tick per level. ---
	// Tells us: (a) which slots have real data, (b) which (if any) matches pParamGC,
	// (c) whether pParamGC is even inside the ChaoSlots[] memory range at all.
	static bool fullScanDone = false;
	if (!fullScanDone)
	{
		fullScanDone = true;
		void* paramGC = chaowp ? (void*)chaowp->pParamGC : nullptr;
		void* slotsEnd = (void*)((char*)ChaoSlots + 24 * sizeof(ChaoData));
		bool paramInRange = paramGC != nullptr && paramGC >= (void*)ChaoSlots && paramGC < slotsEnd;
		printf("[SCAN] pParamGC=%p | ChaoSlots[0]=%p | ChaoSlots end=%p | sizeof(ChaoData)=%zu | pParamGC_in_range=%d\n",
			paramGC, (void*)ChaoSlots, slotsEnd, sizeof(ChaoData), paramInRange);
		for (int j = 0; j < 24; ++j)
		{
			const char* n = ChaoSlots[j].data.Name;
			unsigned char first = (unsigned char)n[0];
			bool looksValid = (first != 0x00 && first != 0xFF);
			bool isMatch = (paramGC != nullptr && (ChaoDataBase*)paramGC == &ChaoSlots[j].data);
			if (looksValid || isMatch)
			{
				printf("[SCAN] ChaoSlots[%02d] @%p name=", j, (void*)&ChaoSlots[j]);
				for (int b = 0; b < 7; ++b)
					printf("%02X ", (unsigned char)n[b]);
				printf("match=%d\n", isMatch);
			}
		}
		printf("[SCAN] done.\n");
	}
}

// eAL_MOTION indices confirmed via SA2Enums.h (same table validated by TOBU==130
// matching the flying motion already used elsewhere in this file):
//   CAPTURE_MORAU    = 202 ("receiving")
//   CAPTURE_SURISURI = 203 ("nuzzling / affectionate rub")
//   CAPTURE_KURUN    = 204 ("happy twirl")
static const int MOTION_CAPTURE_MORAU = 202;
static const int MOTION_CAPTURE_SURISURI = 203;
static const int MOTION_CAPTURE_KURUN = 204;

static void Chao_UpdateAutoCollectFeedback(CustomData* custom, ObjectMaster* obj)
{
	// A new pickup was flagged: (re)start the 3-step sequence from the top, even if
	// one was already mid-way (e.g. Drives collected in quick succession).
	if (custom->playTwirlNextFrame)
	{
		custom->captureSequenceStep = 1;
		custom->captureSequenceTimer = CaptureSequenceStepFrames;
		custom->playTwirlNextFrame = false;

		if (DebugConsole)
		{
			printf("[Capture] Sequence started: step=1 (MORAU) timer=%d\n", custom->captureSequenceTimer);
		}
	}

	if (custom->captureSequenceStep == 0)
	{
		return;
	}

	// Reassert the current step's motion every frame -- these short one-shot poses
	// appear to naturally decay back to the idle/fly animation if not continuously
	// held, unlike the looping flying animation (which only needs periodic retrigger).
	int motion = MOTION_CAPTURE_MORAU;

	switch (custom->captureSequenceStep)
	{
	case 1: motion = MOTION_CAPTURE_MORAU; break;
	case 2: motion = MOTION_CAPTURE_SURISURI; break;
	case 3: motion = MOTION_CAPTURE_KURUN; break;
	}

	AL_SetMotionLink(obj, motion);

	if (custom->captureSequenceTimer > 0)
	{
		--custom->captureSequenceTimer;
	}

	if (custom->captureSequenceTimer == 0)
	{
		if (custom->captureSequenceStep < 3)
		{
			++custom->captureSequenceStep;
			custom->captureSequenceTimer = CaptureSequenceStepFrames;

			if (DebugConsole)
			{
				printf("[Capture] Advanced to step=%d timer=%d\n", custom->captureSequenceStep, custom->captureSequenceTimer);
			}
		}
		else
		{
			if (DebugConsole)
			{
				printf("[Capture] Sequence finished.\n");
			}

			custom->captureSequenceStep = 0; // sequence done, back to normal behavior
			custom->currentAnimation = -1;   // Force the state machine to re-apply the idle/run animation
		}
	}
}

// Debug-only: while DebugConsole is on, cycle chaowp->Icon.NextType with D-Pad Up/Down
// to find the numeric type for icon bubbles (heart, "?", "!", sleep Z, hunger...)
// empirically, since these aren't documented by name in SA2Enums.h -- unlike body
// motion IDs (eAL_MOTION), which are.
// SAFETY: clamped to a conservative range -- an out-of-range icon type previously
// crashed the game by making the native icon-draw code read out-of-bounds memory.
static void Chao_DebugIconCycle(CHAOWK* chaowp, int playerid)
{
	if (!DebugConsole) return;

	if (Controllers[playerid].press & Buttons_Up)
	{
		chaowp->Icon.CurrType = min(ICON_TYPE_MAX, (short)(chaowp->Icon.CurrType + 1));
		chaowp->Icon.NextType = chaowp->Icon.CurrType;
		chaowp->Icon.Timer = 60;
		chaowp->Icon.NextTimer = 60;
		printf("[P%d] Icon.CurrType = %d\n", playerid, chaowp->Icon.CurrType);
	}
	else if (Controllers[playerid].press & Buttons_Down)
	{
		chaowp->Icon.CurrType = max(ICON_TYPE_MIN, (short)(chaowp->Icon.CurrType - 1));
		chaowp->Icon.NextType = chaowp->Icon.CurrType;
		chaowp->Icon.Timer = 60;
		chaowp->Icon.NextTimer = 60;
		printf("[P%d] Icon.CurrType = %d\n", playerid, chaowp->Icon.CurrType);
	}
}

bool CheckFlyButton(int playerid)
{
	return Controllers[playerid].press & Buttons_L && Controllers[playerid].press & Buttons_R;
}

// Use the engine's native A-Life functions to set facial expressions dynamically
static void Chao_UpdateDynamicFace(ObjectMaster* obj, CHAOWK* chaowp, EntityData1* player, CustomData* custom, bool isHandlingChaosDrive)
{
	if (isHandlingChaosDrive || !player) return;

	short newEye = -1;
	short newMouth = -1;

	if (LevelGoalHit)
	{
		newEye = 4; // Happy ^^
		newMouth = 2; // Smile
	}
	// Check actions to determine if we should trigger a new face.
	else if (player->Action == Action_Jump || player->Action == Action_BounceDown || player->Action == Action_BounceUp)
	{
		newEye = 4; // Happy ^^
		newMouth = 2; // Smile
	}
	else if (player->Action == Action_SpinCharge || player->Action == Action_Somersault1 || player->Action == Action_Punch)
	{
		newEye = 3; // Fierce / Cool
		newMouth = 6; // Yell / Wide open
	}
	else if (player->Action == Action_Pain || player->Action == Action_Fall || player->Action == Action_Bound)
	{
		newEye = 1; // Sad / Hurt
		newMouth = 3; // Frown
	}
	else if (player->Action == Action_Skid || player->Action == Action_SkidWithObject || player->Action == Action_BoardBrake)
	{
		newEye = 7; // Dizzy (swirls)
		newMouth = 4; // Wavy
	}
	else if (player->Action == Action_Spring || player->Action == Action_Launch || player->Action == Action_SpringWithObject || player->Action == Action_WaterSlide)
	{
		newEye = 0; // Normal
		newMouth = 1; // Open (O) -> "Whoaaa"
	}
	else if (player->Action == Action_Trick || player->Action == Action_BoardTrick || player->Action == Action_RailTrick)
	{
		newEye = 4; // Happy ^^
		newMouth = 2; // Smile
	}
	else if (player->Action == Action_Board || player->Action == Action_Grind || player->Action == Action_LightDash)
	{
		newEye = 3; // Fierce / Cool
		newMouth = 5; // Snicker
	}
	else if (player->Action == Action_SpinCharge || player->Action == Action_SpinRelease || player->Action == Action_HomingAttack || player->Action == Action_Somersault1 || player->Action == Action_Somersault2 || player->Action == Action_Punch)
	{
		newEye = 3; // Fierce / Angry
		newMouth = 6; // Yell / Wide open
	}
	else if (player->Action == Action_Pulley || player->Action == Action_Hang || player->Action == Action_Whistle)
	{
		newEye = 2; // Sleepy / Relaxed
		newMouth = 2; // Smile
	}

	if (newEye != -1)
	{
		// Native engine functions exported by SA2ModLoader to change the Chao's 3D models and handle internal blinking overrides!
		// The 180 is the timer (3 seconds) before it natively reverts to DefaultEyeNum/DefaultMouthNum.
		Chao_SetEye(obj, newEye, 180);
		if (newMouth != -1)
		{
			Chao_SetMouth(obj, newMouth, 180);
		}
	}
}

static void LevelChao_Follow(ObjectMaster* obj, CHAOWK* chaowp, ChaoLeash* leash, EntityData1* player, CharObj2Base* co2, bool isFlying)
{
	// Temporarily trick the Chao's AI into thinking it's safely on the ground,
	// so it doesn't panic about falling while floating/running behind the player.
	auto oldStatus = chaowp->entity.Status;
	chaowp->entity.Status |= 1; // 1 = On ground flag
	chaowp->entity.Status = oldStatus;

	if (leash->custom.pendingChaosDrive != nullptr)
	{
		// Force Chao to stop and wait for a Yes/No
		bool playerInAir = !(player->Status & 1);
		if (!isFlying && !playerInAir) 
		{
			Rotation rot;
			float startY = max(chaowp->entity.Position.y, player->Position.y) + 20.0f;
			float groundY = (float)GetGroundHeight(chaowp->entity.Position.x, startY, chaowp->entity.Position.z, &rot);
			if (groundY > -10000.0f && std::abs(groundY - chaowp->entity.Position.y) < 25.0f)
			{
				chaowp->entity.Position.y += (groundY - chaowp->entity.Position.y) * 0.4f;
			}
		}

		// Keep looking at the player
		int ang = GetYawAngleToPoint(&chaowp->entity.Position, &player->Position);
		chaowp->entity.Rotation.y = AdjustAngle(chaowp->entity.Rotation.y, ang, 0x200);

		// Play "thinking" pose
		SetChaoAnimation(obj, &leash->custom, (int)eAL_MOTION::HATENA_HATE);
		
		// Show "?" emote bubble indefinitely while waiting
		chaowp->Icon.CurrType = 3; // Type 3 = "?"
		chaowp->Icon.Timer = 120;
		
		// Update position history
		leash->custom.pre = chaowp->entity.Position;
	}
	else
	{
		// End of Level Sequence Override
		if (LevelGoalHit)
		{
			if (!leash->custom.goalSequenceStarted)
			{
				leash->custom.goalSequenceStarted = true;
				SetChaoAnimation(obj, &leash->custom, MOTION_CAPTURE_KURUN);
			}
			chaowp->entity.NextAction = ChaoAct_IdlePlayer;
		}

		switch (chaowp->entity.NextAction) {
		case ChaoAct_FollowPlayer:
			FollowPlayer(chaowp, player, co2, &leash->custom, obj, isFlying);
			Chao_CheckAttack(chaowp, leash, player, co2, obj);
			leash->custom.pre = chaowp->entity.Position;
			break;
		case ChaoAct_IdlePlayer:
			IdlePlayer(chaowp, player, co2, &leash->custom, obj, isFlying);
			Chao_CheckAttack(chaowp, leash, player, co2, obj);
			break;
		case ChaoAct_Attack:
			ChaoAttack(chaowp, player, co2, &leash->custom, obj, isFlying);
			leash->custom.pre = chaowp->entity.Position;
			break;
		}

		bool isTricking = (player->Action == Action_Trick || player->Action == Action_BoardTrick || player->Action == Action_RailTrick);

		if (isFlying)
		{
			if (isTricking)
			{
				SetChaoAnimation(obj, &leash->custom, (int)eAL_MOTION::CAPTURE_KURUN);
			}
			else if (FrameCountIngame % 30 == 0 && leash->custom.captureSequenceStep == 0)
			{
				AL_SetMotionLink(obj, 286); // Fly
				leash->custom.currentAnimation = -1; // Reset so switching to Walk immediately updates its animation
			}
		}
	}

	if (leash->custom.clearIconNextFrame)
	{
		chaowp->Icon.CurrType = 0;
		chaowp->Icon.NextType = 0;
		chaowp->Icon.Timer = 0;
		chaowp->Icon.NextTimer = 0;
		leash->custom.clearIconNextFrame = false;
	}

	Chao_UpdateAutoCollectFeedback(&leash->custom, obj);
	AL_MotionControl(obj);
	AL_IconControl(obj);
	Chao_UpdateDynamicFace(obj, chaowp, player, &leash->custom, leash->custom.pendingChaosDrive != nullptr);
	AL_FaceControl(obj);
	AL_ShapeControl(obj);
	// Intentionally omitting AL_DetectCollision(obj) so the Chao is invincible and intangible while following

	if (CheckFlyButton(chaowp->entity.Index))
	{
		if (isFlying)
		{
			leash->mode = ChaoLeashMode_Walk;
		}
		else
		{
			leash->mode = ChaoLeashMode_Free;
		}
	}
}

static void LevelChao_Normal(ObjectMaster* obj, CHAOWK* chaowp, ChaoLeash* leash)
{
	AL_BehaviorControl(obj);
	Chao_UpdateAutoCollectFeedback(&leash->custom, obj);
	AL_MotionControl(obj);
	AL_IconControl(obj);
	AL_FaceControl(obj);
	AL_ShapeControl(obj);

	if (!(chaowp->entity.Status & StatusChao_Held))
	{
		AL_MOV_Control(obj);

		if (CheckFlyButton(chaowp->entity.Index))
		{
			leash->mode = ChaoLeashMode_Fly;
		}
	}
	
	AL_DetectCollision(obj);

	leash->custom.pre = chaowp->entity.Position;
}

static void LevelChao_UpdateStuff(CustomData* custom)
{
	if (custom->noAttackTimer > 0) custom->noAttackTimer -= 1;
	if (custom->noAutoAttackTimer > 0) custom->noAutoAttackTimer -= 1;
}

void __cdecl Chao_Main_r(ObjectMaster* obj)
{
	CHAOWK* chaowp = (CHAOWK*)obj->Data1.Chao;
	CurrentChaoData = chaowp;

	if (chaowp->entity.Index >= 0 && chaowp->entity.Index < 8)
	{
		CarriedChao[chaowp->entity.Index].custom.chaoPosition = chaowp->entity.Position;
	}

	if (CurrentLevel != LevelIDs::LevelIDs_ChaoWorld)
	{
		SoundsPaused = TRUE;

		if (chaowp->Timer <= 2u)
		{
			AL_IconResetPos(obj);
		}

		EntityData1* player = MainCharObj1[chaowp->entity.Index];
		EntityData2* pmotion = (EntityData2*)MainCharacter[chaowp->entity.Index]->EntityData2;
		CharObj2Base* co2 = MainCharObj2[chaowp->entity.Index];
		ChaoLeash* leash = &CarriedChao[chaowp->entity.Index];

		// If the player cannot be found, act as a normal Chao
		if (player == nullptr)
		{
			Chao_Main_hook.Original(obj);
			return;
		}

		LevelChao_UpdateStuff(&leash->custom);

		// Keep liveParam current every frame: this is the heap-allocated ChaoDataBase
		// the game uses during gameplay and copies back to ChaoSlots[] on garden
		// re-entry. The Drive hook writes stat gains here so they survive that copy.
		leash->liveParam = chaowp->pParamGC;

		Chao_UpdatePowerUpButton(&leash->custom, chaowp->entity.Index);
		ApplyChaoPowerUp(chaowp->entity.Index);
		Chao_DebugIconCycle(chaowp, chaowp->entity.Index);
		Chao_DebugTick(&leash->custom, chaowp->entity.Index, leash->chaoSlotIndex, chaowp); // enable DebugConsole=true in config.ini to activate

		// Run custom actions
		if (leash->mode == ChaoLeashMode_Free)
		{
			chaowp->entity.Status |= 0x40;
			LevelChao_Normal(obj, chaowp, leash);
		}
		else if (leash->mode == ChaoLeashMode_Walk)
		{
			chaowp->entity.Status &= ~0x40;
			LevelChao_Follow(obj, chaowp, leash, player, co2, false);
		}
		else if (leash->mode == ChaoLeashMode_Fly)
		{
			chaowp->entity.Status &= ~0x40;
			LevelChao_Follow(obj, chaowp, leash, player, co2, true);
		}

		++chaowp->Timer;

		if ((chaowp->ChaoFlag & 8) != 0)
		{
			AddToCollisionList(obj);
		}
		else
		{
			Collision_InitThings(obj);
		}

		SoundsPaused = FALSE;
	}
	else
	{
		Chao_Main_hook.Original(obj);
	}
}

void Chao_Init()
{
	Chao_Main_hook.Hook(Chao_Main_r);
}
