#include "FoxRenderer.h"

// Time of day (MainRayTracingScene::TimeOfDay, saved with the environment). The hour, the latitude and the day of the
// year give the sun's place in the sky, as the real sun's: it rises in the east, climbs to its noon height and sets in
// the west, higher and for longer in summer. Its light passes through more air the lower it is, which takes the blue
// out first: white at noon, golden in the evening, red at the horizon. Once it has set, a moon (opposite the sun) lights
// the night, faint and blue. The sky, the environment map, darkens with the sun: warm around sunrise and sunset, then
// through dusk to a dim blue night. The image is brightened a little at night so the game stays playable.
//
// The light is an entity's directional light ("Sun", else the first one): its rotation, colour and intensity follow
// the hour every frame while the time of day is on. The sky's brightness and tint go to the renderer through
// GetDaylight() (VulkanRHI: the environment's intensity and tint, the image's exposure).

#include <cmath>

namespace Fox {

	namespace Scene {

		namespace RayTracing {

			namespace {
				float Smooth(float edge0, float edge1, float x) {
					const float t = glm::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
					return t * t * (3.0f - 2.0f * t);
				}

				// Light through the atmosphere at an elevation (radians), relative to straight overhead: per colour
				// channel, Rayleigh scattering takes blue out much faster than red
				glm::vec3 AtmosphereTransmittance(float elevation) {
					const float degrees = std::max(glm::degrees(elevation), 0.0f);
					// Kasten and Young's air mass: 1 overhead, about 38 at the horizon
					const float airMass = 1.0f / (std::sin(glm::radians(degrees)) + 0.50572f * std::pow(degrees + 6.07995f, -1.6364f));
					const glm::vec3 extinction(0.06f, 0.14f, 0.32f);
					return glm::exp(-extinction * (airMass - 1.0f));
				}
			}

			MainRayTracingScene::DaylightState MainRayTracingScene::ComputeDaylight(const TimeOfDay& settings, glm::vec3& towardsLight,
				glm::vec3& color, float& intensity) {
				DaylightState state;

				// The sun's place: its hour angle (0 at noon), its declination (the season) and the latitude
				const float hour = std::fmod(std::fmod(settings.hour, 24.0f) + 24.0f, 24.0f);
				const float hourAngle = (hour - 12.0f) / 24.0f * glm::two_pi<float>();
				const float day = static_cast<float>(glm::clamp(settings.dayOfYear, 1, 366));
				const float declination = glm::radians(23.44f) * std::sin(glm::two_pi<float>() * (284.0f + day) / 365.0f);
				const float latitude = glm::radians(glm::clamp(settings.latitude, -89.9f, 89.9f));

				// East, north and up components of the direction towards the sun
				const float east = -std::cos(declination) * std::sin(hourAngle);
				const float north = std::cos(latitude) * std::sin(declination) - std::sin(latitude) * std::cos(declination) * std::cos(hourAngle);
				const float up = std::sin(latitude) * std::sin(declination) + std::cos(latitude) * std::cos(declination) * std::cos(hourAngle);

				const float heading = glm::radians(settings.north);
				const glm::vec3 northAxis(std::sin(heading), 0.0f, -std::cos(heading)); // 0: north is -z
				const glm::vec3 eastAxis(std::cos(heading), 0.0f, std::sin(heading));   // 0: east is +x
				const glm::vec3 towardsSun = glm::normalize(east * eastAxis + north * northAxis + glm::vec3(0.0f, up, 0.0f));

				const float elevation = std::asin(glm::clamp(up, -1.0f, 1.0f));
				state.sunElevation = glm::degrees(elevation);
				state.sunAzimuth = std::fmod(glm::degrees(std::atan2(east, north)) + 360.0f, 360.0f);

				// The sun's light: reddened by the air, fading as its disc goes below the horizon
				const glm::vec3 transmittance = AtmosphereTransmittance(elevation);
				const float sunUp = Smooth(-0.015f, 0.04f, up);
				const glm::vec3 sunLight = settings.sunColor * transmittance * std::max(settings.sunIntensity, 0.0f) * sunUp;

				// The moon's: opposite the sun, faint, fading in as dusk deepens
				const float moonUp = Smooth(-0.015f, 0.08f, -up) * Smooth(-0.02f, -0.12f, up);
				const glm::vec3 moonLight = settings.moonColor * std::max(settings.moonIntensity, 0.0f) * moonUp;

				// One light: whichever is brighter (both are almost dark where they change over)
				const auto luminance = [](const glm::vec3& c) { return glm::dot(c, glm::vec3(0.2126f, 0.7152f, 0.0722f)); };
				state.moon = luminance(moonLight) > luminance(sunLight);
				towardsLight = state.moon ? -towardsSun : towardsSun;
				const glm::vec3 light = state.moon ? moonLight : sunLight;
				intensity = std::max({ light.r, light.g, light.b });
				color = intensity > 0.0f ? light / intensity : glm::vec3(1.0f);

				// The sky: full by day, through civil and nautical twilight (the sun 6 and 12 degrees down) to night
				state.daylight = Smooth(-0.21f, 0.1f, up);
				state.skyScale = glm::mix(glm::clamp(settings.nightSky, 0.0f, 1.0f), 1.0f, state.daylight * state.daylight);
				const glm::vec3 dayTint = glm::mix(glm::vec3(1.0f), transmittance / std::max(transmittance.r, 1e-4f), 0.35f);
				glm::vec3 tint = glm::mix(settings.nightTint, dayTint, state.daylight);
				// Warm about sunrise and sunset: strongest with the sun at the horizon
				const float twilight = std::exp(-(up * up) / (0.09f * 0.09f));
				tint = glm::mix(tint, settings.twilightTint, 0.6f * twilight);
				state.skyTint = tint;
				state.exposureOffset = std::max(settings.nightExposure, 0.0f) * (1.0f - state.daylight);
				return state;
			}

			void MainRayTracingScene::UpdateTimeOfDay(float step) {
				TimeOfDay& settings = environment.timeOfDay;
				if (!settings.enabled) {
					daylight = DaylightState{};
					// Turned off: the sun as it was
					if (sunBefore.taken) {
						if (graph.IsValid(sunBefore.entity)) {
							if (LightComponent* light = graph.GetRegistry().TryGet<LightComponent>(sunBefore.entity)) {
								light->color = sunBefore.color;
								light->intensity = sunBefore.intensity;
								Fox::Scene::Transform transform = graph.GetWorldTransform(sunBefore.entity);
								transform.rotation = sunBefore.rotation;
								graph.SetWorldTransform(sunBefore.entity, transform);
								graph.UpdateTransforms();
							}
						}
						sunBefore = SunBefore{};
					}
					return;
				}

				// Time passes on game time while playing (paused: not at all), and in edit mode when asked to
				if (settings.dayLength > 0.0f && (physicsPlaying || settings.runInEditor)) {
					settings.hour = std::fmod(settings.hour + step * 24.0f / settings.dayLength, 24.0f);
				}
				settings.hour = std::fmod(std::fmod(settings.hour, 24.0f) + 24.0f, 24.0f);

				glm::vec3 towardsLight, color;
				float intensity = 0.0f;
				daylight = ComputeDaylight(settings, towardsLight, color, intensity);

				// The sun's entity: the one named, else the first directional light
				auto& registry = graph.GetRegistry();
				Entity sun{};
				LightComponent* sunLight = nullptr;
				registry.Each<LightComponent>([&](Entity entity, LightComponent& light) {
					if (light.type != LightComponent::Type::Directional) {
						return;
					}
					const bool named = !settings.sun.empty() && graph.GetName(entity) == settings.sun;
					if (!sunLight || (named && graph.GetName(sun) != settings.sun)) {
						sun = entity;
						sunLight = &light;
					}
				});
				if (!sunLight) {
					return;
				}
				if (!sunBefore.taken || sunBefore.entity != sun) {
					sunBefore.taken = true;
					sunBefore.entity = sun;
					sunBefore.color = sunLight->color;
					sunBefore.intensity = sunLight->intensity;
					sunBefore.rotation = graph.GetWorldTransform(sun).rotation;
				}

				sunLight->color = color;
				sunLight->intensity = intensity;
				Fox::Scene::Transform transform = graph.GetWorldTransform(sun);
				const glm::quat rotation = RotationTowards(towardsLight);
				if (std::abs(glm::dot(transform.rotation, rotation)) < 0.9999999f) {
					transform.rotation = rotation;
					graph.SetWorldTransform(sun, transform);
					graph.UpdateTransforms();
				}
			}

		}
	}
}
