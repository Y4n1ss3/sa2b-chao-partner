#pragma once

// Global settings exposed by the menu (now using native AskToConsumeDrives)

struct MenuOption {
	const char* name;
	bool* value;
	const char* iniSection;
	const char* iniKey;
};

// Array of options declared in menu.cpp
extern MenuOption options[];
extern const int maxMenuOptions;

// Save all menu settings to the INI file
void SaveAllModSettings();

// Initialize the menu system (called on mod init)
void Menu_OnFrame();

// Returns true if the menu is currently open (used to pause gameplay)
bool IsMenuOpen();
