#pragma once

// The engine's version: the one place it is set. Also read by the executable's version resource
// (FoxVulkanPathTracer.rc, shown in its Properties > Details), and through it by the installer
// (Installer/FoxEngine.iss), which registers it with Windows (Settings > Apps > Installed apps).
//
// It goes up with every change: PATCH with a bug fix, MINOR (PATCH back to 0) with a feature, MAJOR (both back to 0)
// when projects or scenes need more than opening to work. Projects made with an older version are migrated when they
// are opened (Core/Project.cpp, where a step can be added for the new version).
//
// Plain macros only: the resource compiler reads this file too.

#define FOX_ENGINE_VERSION_MAJOR 1
#define FOX_ENGINE_VERSION_MINOR 32
#define FOX_ENGINE_VERSION_PATCH 0

#define FOX_ENGINE_NAME "Fox Engine"
#define FOX_ENGINE_PUBLISHER "Olli Kettunen"

#define FOX_ENGINE_STRINGIFY_(x) #x
#define FOX_ENGINE_STRINGIFY(x) FOX_ENGINE_STRINGIFY_(x)

// "1.2.3"
#define FOX_ENGINE_VERSION_STRING \
	FOX_ENGINE_STRINGIFY(FOX_ENGINE_VERSION_MAJOR) "." \
	FOX_ENGINE_STRINGIFY(FOX_ENGINE_VERSION_MINOR) "." \
	FOX_ENGINE_STRINGIFY(FOX_ENGINE_VERSION_PATCH)

// "1.2.3.0", for the version resource's four parts
#define FOX_ENGINE_VERSION_STRING4 FOX_ENGINE_VERSION_STRING ".0"
