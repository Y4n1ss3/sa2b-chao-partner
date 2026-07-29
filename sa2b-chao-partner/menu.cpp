#include "stdafx.h"
#include "SA2ModLoader.h"
#include "menu.h"
#include "common.h"

extern HelperFunctions HelperFunctionsGlobal;
extern bool AskToConsumeDrives;

DataPointer(char, PauseDisabled, 0x174AFD6);

static void PrintDebugText(int loc, const char* Format, ...)
{
	va_list args;
	va_start(args, Format);
	char buffer[256];
	vsprintf_s(buffer, Format, args);
	va_end(args);
	HelperFunctionsGlobal.DisplayDebugStringFormatted(loc, buffer);
}

// Background sprite removed due to instability in SA2 D3D renderer without a PVM

static bool isMenuOpen = false;
static int menuSelection = 0; // Currently selected option index

MenuOption options[] = {
	{ "Enable AI Assist", &ChaoAssist, "Functionalities", "EnableChaoAssist" },
	{ "Enable Manual Attack", &EnableManualAttack, "Functionalities", "EnableManualAttack" },
	{ "Enable Manual PowerUp", &EnableManualPowerUp, "Functionalities", "EnableManualPowerUp" },
	{ "Auto-Collect Drives", &AutoCollectDrives, "AutoCollect", "Drives" },
	{ "Ask Before Eating Drives", &AskToConsumeDrives, "AutoCollect", "AskToConsumeDrives" },
	{ "Auto-Collect Animals", &AutoCollectAnimals, "AutoCollect", "Animals" },
	{ "Mood Gating for Assist", &EnableMoodGating, "Assist", "EnableMoodGating" },
	{ "Enable Ring Guardian", &EnableRingGuardian, "Rings", "EnableRingGuardian" },
	{ "Enable Ring Defense", &EnableRingDefense, "Rings", "EnableRingDefense" },
	{ "Enable Attack Telegraph", &EnableAttackTelegraph, "Attack", "EnableTelegraph" }
};
const int maxMenuOptions = sizeof(options) / sizeof(MenuOption);

void SaveAllModSettings()
{
	if (ModConfigPath.empty())
		return;

	for (int i = 0; i < maxMenuOptions; ++i)
	{
		WritePrivateProfileStringA(options[i].iniSection, options[i].iniKey, *options[i].value ? "True" : "False", ModConfigPath.c_str());
	}
}

bool IsMenuOpen()
{
	return isMenuOpen;
}

// Helper to center text on screen perfectly
static int GetCenterX(int textLength)
{
	float screenWidth = HorizontalResolution > 0 ? HorizontalResolution : 640.0f;
	// Mod Loader's debug grid allocates EXACTLY 1 fontSize of width per column, regardless of character aspect ratio.
	float fontSize = 16.0f; 
	int totalCols = (int)(screenWidth / fontSize);
	return (totalCols / 2) - (textLength / 2);
}

static int GetCenterY(float percentDown)
{
	float screenHeight = VerticalResolution > 0 ? VerticalResolution : 480.0f;
	float fontSize = 16.0f;
	int totalRows = (int)(screenHeight / fontSize);
	return (int)(totalRows * percentDown);
}

// Rendering Logic
static void MenuDisplay(ObjectMaster* tp)
{
	// 1. Draw HUD during gameplay if menu is NOT open
	if (GameState == GameStates_Ingame && CarriedChao[0].data != nullptr && !isMenuOpen)
	{
		float stamina = CarriedChao[0].custom.stamina;
		float pct = stamina / StaminaMax;
		if (pct < 0.0f) pct = 0.0f;
		if (pct > 1.0f) pct = 1.0f;

		char bar[21];
		int filled = (int)(pct * 20.0f);
		for (int i = 0; i < 20; ++i)
		{
			bar[i] = (i < filled) ? '|' : '.';
		}
		bar[20] = '\0';

		if (pct > 0.5f)
			HelperFunctionsGlobal.SetDebugFontColor(0xFF00FF00); // Green
		else if (pct > 0.2f)
			HelperFunctionsGlobal.SetDebugFontColor(0xFFFFFF00); // Yellow
		else
			HelperFunctionsGlobal.SetDebugFontColor(0xFFFF0000); // Red

		HelperFunctionsGlobal.SetDebugFontSize(16.0f);
		PrintDebugText(NJM_LOCATION(1, GetCenterY(0.92f)), "CHAO STAMINA: [%s]", bar);
		HelperFunctionsGlobal.SetDebugFontColor(0xFFBFBFBF); // Reset color
	}

	if (!isMenuOpen)
		return;

	// Background drawing removed to prevent D3D crash

	// Draw a title
	PrintDebugText(NJM_LOCATION(GetCenterX(24), GetCenterY(0.20f)), "CHAO PARTNER MOD OPTIONS");
	PrintDebugText(NJM_LOCATION(GetCenterX(24), GetCenterY(0.23f)), "========================");
	
	// Draw options dynamically
	for (int i = 0; i < maxMenuOptions; i++)
	{
		float yOffset = 0.30f + (i * 0.05f);
		if (menuSelection == i)
		{
			HelperFunctionsGlobal.SetDebugFontColor(0xFF00FF00); // Green for selected
			PrintDebugText(NJM_LOCATION(GetCenterX(43), GetCenterY(yOffset)), "> %-25s: [ %s ] <", options[i].name, *options[i].value ? "ON " : "OFF");
			HelperFunctionsGlobal.SetDebugFontColor(0xFFBFBFBF); // Reset to default
		}
		else
		{
			PrintDebugText(NJM_LOCATION(GetCenterX(43), GetCenterY(yOffset)), "  %-25s: [ %s ]  ", options[i].name, *options[i].value ? "ON " : "OFF");
		}
	}

	PrintDebugText(NJM_LOCATION(GetCenterX(16), GetCenterY(0.85f)), "Press B to close");
}

// Main Logic Loop
static void MenuExec(ObjectMaster* tp)
{
	if (GameState != GameStates_Ingame)
	{
		if (isMenuOpen)
		{
			isMenuOpen = false;
			ControllerEnabled[0] = 1;
		}
		return;
	}

	// We use ControllersRaw so input is still read even when the player's controller is disabled.
	if (!isMenuOpen)
	{
		if (ControllersRaw[0].press & Buttons_Down)
		{
			isMenuOpen = true;
			ControllerEnabled[0] = 0; // Freeze player input
			PauseDisabled = 1;        // Prevent regular pause
			TimerStopped = 1;         // Freeze the in-game timer
			return; // Wait for next frame to process menu inputs
		}
	}
	else
	{
		if (ControllersRaw[0].press & Buttons_B)
		{
			isMenuOpen = false;
			ControllerEnabled[0] = 1;
			PauseDisabled = 0;
			TimerStopped = 0;
			return;
		}
	}

	if (!isMenuOpen)
		return;

	// Handle Menu Input
	if (ControllersRaw[0].press & Buttons_Down)
	{
		menuSelection++;
		if (menuSelection >= maxMenuOptions)
			menuSelection = 0;
	}
	else if (ControllersRaw[0].press & Buttons_Up)
	{
		menuSelection--;
		if (menuSelection < 0)
			menuSelection = maxMenuOptions - 1;
	}

	if ((ControllersRaw[0].press & Buttons_Left) || (ControllersRaw[0].press & Buttons_Right) || (ControllersRaw[0].press & Buttons_A))
	{
		// Toggle the selected option
		*options[menuSelection].value = !(*options[menuSelection].value);
		SaveAllModSettings(); // Write all new settings to config.ini immediately
	}

	// Tell the game engine to draw this task's Display Sub (MenuDisplay)
	if (tp->DisplaySub)
	{
		tp->DisplaySub(tp);
	}
}

// Task management
static ObjectMaster* menuTask = nullptr;

static void MenuDelete(ObjectMaster* tp)
{
	menuTask = nullptr;
}

void Menu_OnFrame()
{
	if (GameState == GameStates_Ingame)
	{
		if (!menuTask)
		{
			// Create a persistent background task at index 0 (System Task)
			menuTask = LoadObject(0, "ChaoMenuTask", MenuExec, 0);
			if (menuTask)
			{
				menuTask->DisplaySub = MenuDisplay;
				menuTask->DeleteSub = MenuDelete;
			}
		}
	}
}
