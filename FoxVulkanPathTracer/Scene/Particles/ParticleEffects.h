#pragma once

// Particle effects as assets: the built-in presets (one emitter each: smoke, steam, embers, snow, fireworks, ...; or a
// composite of several: a campfire is its flames, its smoke and its embers) and effect files (Effects/*.foxfx), which
// hold the same as JSON:
//
// { "name": "Campfire", "category": "Fire", "description": "...",
//   "emitters": [ { "name": "Flames", "offset": [0, 0, 0], "rotation": [0, 0, 0], "particles": { ...ParticleComponent... } },
//                 { "name": "Smoke", "offset": [0, 1.2, 0], "particles": { ... } } ] }
//
// An effect of one emitter at its origin becomes one entity; others a root entity with a child per emitter (at its
// offset, turned by its rotation in degrees). The Particle Editor, scripts (Effects.Spawn) and MCP spawn and save them.

#include "FoxVulkanPathTracer/Scene/ECS/Components.h"

#include <string>
#include <vector>

namespace Fox {

	namespace Scene {

		// A ParticleComponent's settings as JSON (Scene/SceneFile.cpp; indent < 0: on one line)
		std::string ParticleSettingsJson(const ParticleComponent& particles, int indent = -1);
		// Reads settings (what the text leaves out: its default); its scene state is kept
		bool ReadParticleSettings(const std::string& text, ParticleComponent& particles, std::string& error);
		// Changes the settings the JSON object names, keeping the rest (an unknown name is an error)
		bool PatchParticleSettings(ParticleComponent& particles, const std::string& patch, std::string& error);

		namespace Particles {

			static constexpr const char* FOLDER = "Effects";
			static constexpr const char* EXTENSION = ".foxfx";

			struct Emitter {
				std::string name;
				glm::vec3 offset{ 0.0f };
				glm::vec3 rotation{ 0.0f }; // Degrees (Euler, as the inspector)
				ParticleComponent settings;
			};

			struct Effect {
				std::string name;
				std::string category;
				std::string description;
				std::vector<Emitter> emitters;
				std::string file;           // Where it was read from (empty: built in)
			};

			// Every built-in effect, by category
			const std::vector<Effect>& BuiltIn();
			// Effect files in Effects/ (paths)
			std::vector<std::string> ListFiles();
			// A built-in effect by its name (case and spaces ignored), else an effect file (a path, or its name in Effects/)
			bool Find(const std::string& name, Effect& effect, std::string& error);
			bool Save(const Effect& effect, const std::string& path, std::string& error);
			std::string ToJson(const Effect& effect, int indent = 2);
			bool FromJson(const std::string& text, Effect& effect, std::string& error);
			// Effects/<name>.foxfx (a path as it is)
			std::string PathOf(const std::string& name);
			// A custom emitter's default settings (what the editor's "New emitter" starts from)
			ParticleComponent CustomDefaults();
		}
	}
}
