// Scene files: the content of MainRayTracingScene as JSON (Scenes/*.json).
//
// {
//   "version": 4,
//   "camera":      { "position": [x, y, z], "target": [x, y, z] },
//   "environment": { "ground": true, "groundHeight": -3.73, "groundMaterial": {...} },
//   "entities": [
//     { "name": "Cabin", "active": true, "parent": -1,
//       "components": { "transform": {...}, "mesh": { "type": "model", "file": "Models/cabin.glb", "displacement": false } } },
//     { "name": "Glass ball", "parent": 0,
//       "components": { "transform": {...}, "mesh": { "type": "sphere", "radius": 1.2, "material": {...} } } },
//     { "name": "Tree 1", "components": { "transform": {...}, "mesh": { "type": "tree", "asset": 0 } } },
//     { "name": "Sun", "components": { "transform": {...}, "light": { "type": "directional", "color": [1, 0.58, 0.3], "intensity": 18,
//                                                                        "angularRadius": 1.2 } } }
//   ],
//   "cameraPaths": [ { "name": "Path 1", "speed": 4, "ease": 1.5, "loop": false, "lookAlongPath": false,
//                      "keys": [ { "position": [x, y, z], "target": [x, y, z] }, ... ] } ],
//   "activeCameraPath": 0,
//   "cutscenes": [ { "name": "Intro", "duration": 12, "camera": [ { "time": 0, "position": [...], "target": [...] }, ... ],
//                    "events": [ { "time": 1, "type": "animation", "entity": "Fox", "name": "Walk" }, ... ] } ]
// }
//
// Entities are listed parents first; "parent" is the index of the parent in the list (-1 or missing: a root), and
// siblings keep their order. An entity has the components listed (no "transform": it has none).
// A transform is { "position": [x, y, z], "rotation": [x, y, z] (Euler angles, degrees), "scale": [x, y, z] }.
// Version 1 files (lists of "models", "spheres" and "trees" in place of "entities") still load, as root entities.
// Trees are listed once each in "treeAssets": [ { "shape": {...}, "look": {...}, "wind": {...} } ], and a tree mesh refers
// to one by index ({ "type": "tree", "asset": 0 }): entities sharing a tree are its instances. Before version 4 each tree
// mesh held its own shape, look and wind.
// Before version 3 the sun was part of the environment ("sun", "sunDirection", "sunColor", "sunIntensity",
// "sunAngularRadius"): such files get a "Sun" entity with a directional light in its place.
// Every value is optional: what a file leaves out keeps its default, so files stay readable by later versions.

#include "FoxRenderer.h"
#include "FoxVulkanPathTracer/Core/Version.h"
#include "FoxVulkanPathTracer/Core/TinyGLTF/json.hpp"

#include <charconv>
#include <filesystem>
#include <unordered_map>
#include <fstream>
#include <set>

using json = nlohmann::json;

// --- glm ---
namespace nlohmann {
	template<> struct adl_serializer<glm::vec2> {
		static void to_json(json& j, const glm::vec2& v) { j = { v.x, v.y }; }
		static void from_json(const json& j, glm::vec2& v) { v = glm::vec2(j.at(0).get<float>(), j.at(1).get<float>()); }
	};
	template<> struct adl_serializer<glm::vec3> {
		static void to_json(json& j, const glm::vec3& v) { j = { v.x, v.y, v.z }; }
		static void from_json(const json& j, glm::vec3& v) { v = glm::vec3(j.at(0).get<float>(), j.at(1).get<float>(), j.at(2).get<float>()); }
	};
	template<> struct adl_serializer<glm::vec4> {
		static void to_json(json& j, const glm::vec4& v) { j = { v.x, v.y, v.z, v.w }; }
		static void from_json(const json& j, glm::vec4& v) {
			v = glm::vec4(j.at(0).get<float>(), j.at(1).get<float>(), j.at(2).get<float>(), j.size() > 3 ? j.at(3).get<float>() : 1.0f);
		}
	};
}

namespace {
	// Every number in the scene is a float, but JSON keeps doubles: 0.07f would be written as 0.07000000029802322.
	// Each one is written with the fewest digits that read back as the same float instead.
	void ShortenFloats(json& value) {
		if (value.is_structured()) {
			for (auto& child : value) {
				ShortenFloats(child);
			}
		}
		else if (value.is_number_float()) {
			char text[32];
			const auto result = std::to_chars(text, text + sizeof(text), static_cast<float>(value.get<double>()));
			value = std::strtod(std::string(text, result.ptr).c_str(), nullptr);
		}
	}
}

namespace Fox {

	namespace Graphics {
		namespace Geometry {
			NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ClosedSpline, points)

			// Everything but the height map callbacks, which come from the tree's look
			NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(TreeSettings,
				trunkLength, trunkRadius, trunkTaper, trunkCylinders,
				crossSection, crossSectionBase, crossSectionTop, branchCrossSection, trunkCurve,
				trunkProfile, branchProfile, trunkTwist, surfaceColumns, surfaceRows, surface, surfaceOnBranches, irregularity, irregularityScale,
				branchLevels, firstBranchHeight, trunkBranches, branchBranches, branchAngle, branchLengthRatio, branchRadiusRatio,
				upwardTendency, ringsPerCylinder,
				seed, bendiness, trunkWander, angleVariation, lengthVariation, positionVariation, azimuthVariation,
				leafSizeVariation, leafRollVariation,
				textureSize, displacementScale, displacementMidlevel, detailEdgeLength, minDisplacedRadius,
				leaves, leafLevel, leavesPerCylinder, leafSize, leafColumns, leafRows, leafCurl,
				leafDisplacementScale, leafDisplacementMidlevel,
				fruit, fruitClusters, fruitPerCluster, fruitRadius, fruitClusterSize, fruitHang, fruitSizeVariation)
		}
	}

	namespace Graphics::Vulkan {
		// By name; one not known (or missing: older scenes) is AgX
		NLOHMANN_JSON_SERIALIZE_ENUM(PostProcessor::ToneMapper, {
			{ PostProcessor::ToneMapper::AgX, "agx" },
			{ PostProcessor::ToneMapper::Aces, "aces" },
			{ PostProcessor::ToneMapper::Hable, "hable" },
			{ PostProcessor::ToneMapper::Reinhard, "reinhard" },
			{ PostProcessor::ToneMapper::PbrNeutral, "pbr_neutral" },
			{ PostProcessor::ToneMapper::GranTurismo, "gran_turismo" },
		})
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(PostProcessor::Grade, toneMapper, exposure, brightness, contrast, saturation, bloom, zoomBlur, zoomBlurCenterX, zoomBlurCenterY, wireframeColor)
	}

	namespace Animation {
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(WindSkeleton::Settings,
			windDirection, windSpeed, gustStrength, gustSpeed, turbulence,
			trunkFrequency, maxFrequency, dampingRatio, response, maxAngle)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(TreeGrowth, enabled, duration, startScale, leafLag, loop)
	}

	namespace Scene {
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(CameraKey, position, target)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(CameraComponent, enabled, fov, priority)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(DestructibleComponent, enabled, size, pieces, chunks, seed, detailCenter, detailBias,
			outside, outsideTexture, inside, insideTexture, tiling, strength, impactDamage, minImpactSpeed, damageRadius, anchored, breakSpeed,
			density, friction, restitution, layer, debrisLifetime)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(AnimatorBlendClip, clip, threshold)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(AnimatorState, name, clips, parameter, speed, loop, matchSpeed)
		NLOHMANN_JSON_SERIALIZE_ENUM(AnimatorCondition::Op, {
			{ AnimatorCondition::Op::Greater, "greater" }, { AnimatorCondition::Op::Less, "less" }, { AnimatorCondition::Op::True, "true" },
			{ AnimatorCondition::Op::False, "false" }, { AnimatorCondition::Op::Trigger, "trigger" } })
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(AnimatorCondition, parameter, op, value)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(AnimatorTransition, from, to, conditions, fade, exitTime)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(AnimatorParameter, name, value)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(AnimatorStateMachine, enabled, entry, states, transitions, parameters, speedParameter, speedSmoothing)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(AnimatorComponent, enabled, clips, startClip, playOnStart, previewInEditor, speed, fade,
			stateMachine)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(IKTarget, entity, joint, point)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(IKLimb, upper, middle, end)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(IKComponent::Feet, enabled, hips, left, right, kneeForward, rayAbove, rayBelow,
			maxHipsDrop, maxFootRaise, alignToSlope, maxSlope, plantHeight, smoothing, weight)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(IKComponent::LookAt, enabled, joints, shares, forward, target, maxAngle, speed, blendTime, weight)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(IKComponent::Aim, enabled, joints, shares, hand, weapon, gripPosition, gripRotation, axis,
			muzzle, target, aiming, supportHand, support, supportGrip, elbowOut, maxAngle, iterations, speed, blendTime, weight)
		NLOHMANN_JSON_SERIALIZE_ENUM(IKComponent::Goal::Type, {
			{ IKComponent::Goal::Type::TwoBone, "twoBone" }, { IKComponent::Goal::Type::Chain, "chain" },
			{ IKComponent::Goal::Type::LookAt, "lookAt" } })
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(IKComponent::Goal, name, enabled, type, joints, target, pole, matchRotation, forward,
			maxAngle, iterations, blendTime, weight)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(IKComponent, enabled, inEditor, weight, feet, lookAt, aim, goals)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MorphComponent::Weight, target, weight)
		NLOHMANN_JSON_SERIALIZE_ENUM(MorphComponent::Wave::Shape, {
			{ MorphComponent::Wave::Shape::Sine, "sine" }, { MorphComponent::Wave::Shape::Pulse, "pulse" } })
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MorphComponent::Wave, target, enabled, shape, period, low, high, pulse, phase, jitter)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MorphComponent, enabled, inEditor, smoothing, weights, waves)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(FaceComponent::Pose, name, weights)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(FaceComponent, enabled, inEditor, expressions, expression, expressionWeight,
			blendTime, visemes, speechRate, mouthIntensity, mouthSmoothing, autoBlink, blinkTargets, blinkInterval, blinkDuration,
			blinkJitter, eyesMove, eyeLeft, eyeRight, eyeUp, eyeDown, eyeYawRange, eyeUpRange, eyeDownRange, gazeYaw, gazePitch,
			lookAt, eyeSpeed, eyeDarts, dartAmount, dartInterval, defaultsMade)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(FoliageComponent, enabled, walkThrough, strength, maxAngle, frequency, damping, margin,
			height, maxChain)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(DecalComponent, enabled, image, normalMap, color, opacity, size, roughness,
			paintRoughness, metallic, paintMetallic, normalStrength, maxAngle, depthFade, layer)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(MaterialComponent, enabled, material, slots, parameters)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(UILayout, anchorMin, anchorMax, offset, size, pivot, rotation, scale, layer)
		NLOHMANN_JSON_SERIALIZE_ENUM(UIAnimationComponent::Property, {
			{ UIAnimationComponent::Property::Position, "position" }, { UIAnimationComponent::Property::Scale, "scale" },
			{ UIAnimationComponent::Property::Rotation, "rotation" }, { UIAnimationComponent::Property::Alpha, "alpha" },
			{ UIAnimationComponent::Property::Tint, "tint" } })
		NLOHMANN_JSON_SERIALIZE_ENUM(UIAnimationComponent::Easing, {
			{ UIAnimationComponent::Easing::Linear, "linear" }, { UIAnimationComponent::Easing::SineIn, "sineIn" },
			{ UIAnimationComponent::Easing::SineOut, "sineOut" }, { UIAnimationComponent::Easing::SineInOut, "sineInOut" },
			{ UIAnimationComponent::Easing::QuadIn, "quadIn" }, { UIAnimationComponent::Easing::QuadOut, "quadOut" },
			{ UIAnimationComponent::Easing::QuadInOut, "quadInOut" }, { UIAnimationComponent::Easing::CubicIn, "cubicIn" },
			{ UIAnimationComponent::Easing::CubicOut, "cubicOut" }, { UIAnimationComponent::Easing::CubicInOut, "cubicInOut" },
			{ UIAnimationComponent::Easing::ExpoIn, "expoIn" }, { UIAnimationComponent::Easing::ExpoOut, "expoOut" },
			{ UIAnimationComponent::Easing::ExpoInOut, "expoInOut" }, { UIAnimationComponent::Easing::BackIn, "backIn" },
			{ UIAnimationComponent::Easing::BackOut, "backOut" }, { UIAnimationComponent::Easing::BackInOut, "backInOut" },
			{ UIAnimationComponent::Easing::ElasticIn, "elasticIn" }, { UIAnimationComponent::Easing::ElasticOut, "elasticOut" },
			{ UIAnimationComponent::Easing::ElasticInOut, "elasticInOut" }, { UIAnimationComponent::Easing::BounceIn, "bounceIn" },
			{ UIAnimationComponent::Easing::BounceOut, "bounceOut" }, { UIAnimationComponent::Easing::BounceInOut, "bounceInOut" } })
		NLOHMANN_JSON_SERIALIZE_ENUM(UIAnimationComponent::Repeat, {
			{ UIAnimationComponent::Repeat::Once, "once" }, { UIAnimationComponent::Repeat::Loop, "loop" },
			{ UIAnimationComponent::Repeat::PingPong, "pingPong" } })
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(UIAnimationComponent::Step, property, to, useFrom, from, duration, delay, easing, withPrevious)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(UIAnimationComponent, enabled, steps, repeat, speed, playOnStart, previewInEditor)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(UICanvasComponent, enabled, resolution, width, billboard, glow, interactDistance)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(UIButtonComponent, enabled, playOnClick, withChildren, activateOnClick, activeSeconds, hoverTint, hoverScale, pressedScale, stateOnClick)
		NLOHMANN_JSON_SERIALIZE_ENUM(UIDraggableComponent::Axis, {
			{ UIDraggableComponent::Axis::Both, "both" }, { UIDraggableComponent::Axis::Horizontal, "horizontal" },
			{ UIDraggableComponent::Axis::Vertical, "vertical" } })
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(UIDraggableComponent, enabled, axis, stayInside, toFront, snap, dropOn, snapToTarget, returnBack)
		NLOHMANN_JSON_SERIALIZE_ENUM(UIStateMachineComponent::Order, {
			{ UIStateMachineComponent::Order::InOrder, "inOrder" }, { UIStateMachineComponent::Order::Reverse, "reverse" },
			{ UIStateMachineComponent::Order::FromCenter, "fromCenter" }, { UIStateMachineComponent::Order::Random, "random" } })
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(UIStateMachineComponent::Pose, element, layout, alpha)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(UIStateMachineComponent::State, name, poses, next, hold)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(UIStateMachineComponent::Transition, from, to, duration, easing, stagger, order, arc, spins, pop, fade)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(UIStateMachineComponent, enabled, states, transitions, defaultTransition, initial)
		NLOHMANN_JSON_SERIALIZE_ENUM(TextComponent::Space, { { TextComponent::Space::World, "world" }, { TextComponent::Space::Screen, "screen" } })
		NLOHMANN_JSON_SERIALIZE_ENUM(TextComponent::Style, { { TextComponent::Style::Flat, "flat" }, { TextComponent::Style::Extruded, "extruded" } })
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(TextComponent, enabled, text, font, space, style, billboard, size, align, lineSpacing,
			letterSpacing, color, fill, mask, roughness, metallic, emission, depth, subdivisions, displacement, displacementScale,
			layout)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(SpriteComponent, enabled, image, mask, color, layout, keepAspect)
		NLOHMANN_JSON_SERIALIZE_ENUM(ParticleComponent::Effect, {
			{ ParticleComponent::Effect::Fire, "fire" }, { ParticleComponent::Effect::Magic, "magic" }, { ParticleComponent::Effect::Leaves, "leaves" },
			{ ParticleComponent::Effect::Orbs, "orbs" }, { ParticleComponent::Effect::Sparks, "sparks" },
			{ ParticleComponent::Effect::Rain, "rain" }, { ParticleComponent::Effect::Custom, "custom" } })
		NLOHMANN_JSON_SERIALIZE_ENUM(ParticleComponent::Shape, {
			{ ParticleComponent::Shape::Point, "point" }, { ParticleComponent::Shape::Sphere, "sphere" }, { ParticleComponent::Shape::Hemisphere, "hemisphere" },
			{ ParticleComponent::Shape::Box, "box" }, { ParticleComponent::Shape::Disc, "disc" }, { ParticleComponent::Shape::Ring, "ring" },
			{ ParticleComponent::Shape::Cone, "cone" }, { ParticleComponent::Shape::Line, "line" } })
		NLOHMANN_JSON_SERIALIZE_ENUM(ParticleComponent::Render, {
			{ ParticleComponent::Render::Billboard, "billboard" }, { ParticleComponent::Render::Stretched, "stretched" },
			{ ParticleComponent::Render::Flat, "flat" }, { ParticleComponent::Render::Tumbling, "tumbling" } })
		NLOHMANN_JSON_SERIALIZE_ENUM(ParticleComponent::Look, {
			{ ParticleComponent::Look::Glow, "glow" }, { ParticleComponent::Look::Lit, "lit" }, { ParticleComponent::Look::Heat, "heat" },
			{ ParticleComponent::Look::Liquid, "liquid" } })
		NLOHMANN_JSON_SERIALIZE_ENUM(ParticleComponent::Collision, {
			{ ParticleComponent::Collision::None, "none" }, { ParticleComponent::Collision::Bounce, "bounce" },
			{ ParticleComponent::Collision::Die, "die" }, { ParticleComponent::Collision::Stick, "stick" } })
		NLOHMANN_JSON_SERIALIZE_ENUM(ParticleComponent::Flipbook, {
			{ ParticleComponent::Flipbook::OverLife, "overLife" }, { ParticleComponent::Flipbook::Random, "random" },
			{ ParticleComponent::Flipbook::Loop, "loop" } })
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ParticleComponent::ColorKey, t, color)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ParticleComponent::SizeKey, t, size)
		// More settings than the JSON macros take (63): listed here instead. What a file leaves out keeps its default.
#define FOX_PARTICLE_FIELDS(X) X(enabled) X(effect) X(maxParticles) X(rate) X(lifetime) X(size) X(speed) X(spread) X(height) \
			X(color) X(color2) X(brightness) X(windSpeed) X(light) X(lightIntensity) X(particleLights) X(litParticles) \
			X(particleLightIntensity) X(burst) X(ramp) X(followCamera) X(texture) X(playSpeed) X(volumetric) X(flameHeight) \
			X(turbulence) X(shape) X(shapeSize) X(fromSurface) X(direction) X(cone) X(radial) X(speedVariation) X(lifeVariation) \
			X(sizeVariation) X(gravity) X(drag) X(turbulenceScale) X(vortex) X(attraction) X(spinSpeed) X(colors) X(sizes) \
			X(colorVariation) X(burstHue) X(look) X(render) X(stretch) X(sprite) X(columns) X(rows) X(flipbook) X(flipbookSpeed) \
			X(softAlpha) X(opacity) X(castShadows) X(roughness) X(flicker) X(cooling) X(collision) X(bounciness) X(duration) \
			X(loop) X(delay) X(loopDelay) X(burstArea)
		void to_json(json& j, const ParticleComponent& p) {
			j = json::object();
#define FOX_PARTICLE_TO(field) j[#field] = p.field;
			FOX_PARTICLE_FIELDS(FOX_PARTICLE_TO)
#undef FOX_PARTICLE_TO
		}
		void from_json(const json& j, ParticleComponent& p) {
			const ParticleComponent defaults{};
#define FOX_PARTICLE_FROM(field) p.field = j.contains(#field) ? j.at(#field).get<decltype(p.field)>() : defaults.field;
			FOX_PARTICLE_FIELDS(FOX_PARTICLE_FROM)
#undef FOX_PARTICLE_FROM
		}

		std::string ParticleSettingsJson(const ParticleComponent& particles, int indent) {
			json j = particles;
			ShortenFloats(j);
			return j.dump(indent);
		}

		bool ReadParticleSettings(const std::string& text, ParticleComponent& particles, std::string& error) {
			try {
				const json j = json::parse(text);
				if (!j.is_object()) {
					error = "particle settings must be a JSON object";
					return false;
				}
				ParticleComponent read = particles; // Its scene state kept
				from_json(j, read);
				particles = std::move(read);
				return true;
			}
			catch (const std::exception& e) {
				error = e.what();
				return false;
			}
		}

		bool PatchParticleSettings(ParticleComponent& particles, const std::string& patch, std::string& error) {
			try {
				const json changes = json::parse(patch);
				if (!changes.is_object()) {
					error = "the changes must be a JSON object";
					return false;
				}
				json j = particles;
				for (auto it = changes.begin(); it != changes.end(); ++it) {
					if (!j.contains(it.key())) {
						error = "no particle setting '" + it.key() + "'";
						return false;
					}
				}
				j.merge_patch(changes);
				ParticleComponent read = particles;
				from_json(j, read);
				particles = std::move(read);
				return true;
			}
			catch (const std::exception& e) {
				error = e.what();
				return false;
			}
		}
		NLOHMANN_JSON_SERIALIZE_ENUM(ClothComponent::Pins, {
			{ ClothComponent::Pins::None, "none" }, { ClothComponent::Pins::TopEdge, "topEdge" }, { ClothComponent::Pins::TopCorners, "topCorners" },
			{ ClothComponent::Pins::LeftEdge, "leftEdge" }, { ClothComponent::Pins::Corners, "corners" } })
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ClothComponent, enabled, size, resolution, flat, pins, density, stretch, bend, damping,
			thickness, friction, selfCollision, substeps, windSpeed, drag, tearable, tearStrain, color, roughness, texture, tiling, alphaCutoff)
		NLOHMANN_JSON_SERIALIZE_ENUM(PathFollowerComponent::Forward, {
			{ PathFollowerComponent::Forward::PlusZ, "+z" }, { PathFollowerComponent::Forward::MinusZ, "-z" },
			{ PathFollowerComponent::Forward::PlusX, "+x" }, { PathFollowerComponent::Forward::MinusX, "-x" },
		})
		NLOHMANN_JSON_SERIALIZE_ENUM(PathFollowerComponent::End, {
			{ PathFollowerComponent::End::Loop, "loop" }, { PathFollowerComponent::End::PingPong, "pingPong" },
			{ PathFollowerComponent::End::Stop, "stop" },
		})
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(PathFollowerComponent, enabled, points, closed, end, speed, startOffset, faceDirection,
			forward, bank, followGround, height)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(TerrainPathComponent, enabled, points, waypoints, closed, width, shoulder, flatten, depth,
			smoothing, layer, paint, edgeSoftness, edgeNoise, displace, displacementMap, displacementStrength, displacementTiling,
			displacementAlongPath, slopeCost, maxSlope, meander, pointSpacing, seed)
		NLOHMANN_JSON_SERIALIZE_ENUM(BehaviorNode::Type, {
			{ BehaviorNode::Type::Sequence, "sequence" }, { BehaviorNode::Type::Selector, "selector" },
			{ BehaviorNode::Type::Parallel, "parallel" }, { BehaviorNode::Type::RandomSelector, "randomSelector" },
			{ BehaviorNode::Type::Inverter, "inverter" }, { BehaviorNode::Type::Succeeder, "succeeder" },
			{ BehaviorNode::Type::Repeat, "repeat" }, { BehaviorNode::Type::RepeatUntilFail, "repeatUntilFail" },
			{ BehaviorNode::Type::Cooldown, "cooldown" }, { BehaviorNode::Type::TimeLimit, "timeLimit" },
			{ BehaviorNode::Type::IsNear, "isNear" }, { BehaviorNode::Type::CanSee, "canSee" },
			{ BehaviorNode::Type::Compare, "compare" }, { BehaviorNode::Type::Chance, "chance" },
			{ BehaviorNode::Type::Wait, "wait" }, { BehaviorNode::Type::MoveTo, "moveTo" },
			{ BehaviorNode::Type::Patrol, "patrol" }, { BehaviorNode::Type::Wander, "wander" },
			{ BehaviorNode::Type::Chase, "chase" }, { BehaviorNode::Type::Flee, "flee" },
			{ BehaviorNode::Type::Face, "face" }, { BehaviorNode::Type::Animate, "animate" },
			{ BehaviorNode::Type::AnimatorParam, "animatorParam" }, { BehaviorNode::Type::SetValue, "setValue" },
			{ BehaviorNode::Type::Event, "event" }, { BehaviorNode::Type::Log, "log" }, { BehaviorNode::Type::Stop, "stop" },
		})
		NLOHMANN_JSON_SERIALIZE_ENUM(BehaviorNode::Op, {
			{ BehaviorNode::Op::Greater, ">" }, { BehaviorNode::Op::Less, "<" }, { BehaviorNode::Op::Equal, "==" },
			{ BehaviorNode::Op::NotEqual, "!=" }, { BehaviorNode::Op::Add, "+=" },
		})
		// A node keeps only what differs from the defaults, so tree files stay readable
		void to_json(nlohmann::json& j, const BehaviorNode& node) {
			j = nlohmann::json::object();
			j["type"] = node.type;
			if (!node.name.empty()) j["name"] = node.name;
			if (!node.enabled) j["enabled"] = false;
			if (!node.entity.empty()) j["entity"] = node.entity;
			if (!node.key.empty()) j["key"] = node.key;
			if (!node.text.empty()) j["text"] = node.text;
			if (!node.detail.empty()) j["detail"] = node.detail;
			if (node.a != 0.0f) j["a"] = node.a;
			if (node.b != 0.0f) j["b"] = node.b;
			if (node.op != BehaviorNode::Op::Greater) j["op"] = node.op;
			if (node.flag) j["flag"] = true;
			if (node.point != glm::vec3(0.0f)) j["point"] = node.point;
			if (!node.points.empty()) j["points"] = node.points;
			if (!node.children.empty()) {
				nlohmann::json children = nlohmann::json::array();
				for (const BehaviorNode& child : node.children) {
					nlohmann::json c;
					to_json(c, child);
					children.push_back(std::move(c));
				}
				j["children"] = std::move(children);
			}
		}
		void from_json(const nlohmann::json& j, BehaviorNode& node) {
			node = BehaviorNode{};
			if (!j.is_object()) return;
			node.type = j.value("type", BehaviorNode::Type::Sequence);
			node.name = j.value("name", std::string());
			node.enabled = j.value("enabled", true);
			node.entity = j.value("entity", std::string());
			node.key = j.value("key", std::string());
			node.text = j.value("text", std::string());
			node.detail = j.value("detail", std::string());
			node.a = j.value("a", 0.0f);
			node.b = j.value("b", 0.0f);
			node.op = j.value("op", BehaviorNode::Op::Greater);
			node.flag = j.value("flag", false);
			node.point = j.value("point", glm::vec3(0.0f));
			node.points = j.value("points", std::vector<glm::vec3>());
			if (const auto children = j.find("children"); children != j.end() && children->is_array()) {
				for (const nlohmann::json& c : *children) {
					BehaviorNode child;
					from_json(c, child);
					node.children.push_back(std::move(child));
				}
			}
		}
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(BehaviorTreeComponent::Value, name, value)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(BehaviorTreeComponent, enabled, file, root, blackboard, speed, turnRate, eyeHeight,
			restartOnEnd)
		NLOHMANN_JSON_SERIALIZE_ENUM(FlockComponent::Mode, {
			{ FlockComponent::Mode::Air, "air" }, { FlockComponent::Mode::Ground, "ground" },
		})
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(FlockComponent, enabled, model, birdColor, count, seed, leader, drawLeader, leaderScale,
			mode, minScale, maxScale, minSpeed, maxSpeed, maxAcceleration, neighbourRadius, separationRadius, separation, alignment,
			cohesion, follow, followDistance, spread, minHeight, bank, flap, previewInEditor)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(ClutterComponent, enabled, model, size, density, seed, minScale, maxScale,
			randomTurn, alignToGround, maxSlope, sink, edgeFade, terrainLayer, faceCamera, sway, grassColor, grassHeight, blades)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(SoundComponent, enabled, file, volume, pitch, loop, playOnStart, music, spatial,
			minDistance, maxDistance)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(VolumeComponent, enabled, size, round, softness, density, color, anisotropy,
			glow, glowStrength, noiseSize, noiseStrength, velocity)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(TerrainLayer, name, albedo, normal, roughness, metallic, occlusion, height,
			normalGreenUp, tiling, tint, roughnessScale, normalStrength, emissive, emissiveStrength)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(TerrainSettings, size, resolution, blendResolution, position, blendSoftness, layers, detailFactor, detailStrength, meshPatchCells, wireframe)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(CameraPath, name, speed, ease, loop, lookAlongPath, keys)
		NLOHMANN_JSON_SERIALIZE_ENUM(CutsceneCameraKey::Ease, {
			{ CutsceneCameraKey::Ease::Smooth, "smooth" }, { CutsceneCameraKey::Ease::Linear, "linear" },
			{ CutsceneCameraKey::Ease::In, "in" }, { CutsceneCameraKey::Ease::Out, "out" } })
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(CutsceneCameraKey, time, cut, ease, position, target, fov, positionEntity, lookAt, path)
		NLOHMANN_JSON_SERIALIZE_ENUM(CutsceneEvent::Type, {
			{ CutsceneEvent::Type::Script, "script" }, { CutsceneEvent::Type::Animation, "animation" },
			{ CutsceneEvent::Type::StopAnimation, "stopAnimation" }, { CutsceneEvent::Type::WalkTo, "walkTo" },
			{ CutsceneEvent::Type::MoveTo, "moveTo" }, { CutsceneEvent::Type::Teleport, "teleport" },
			{ CutsceneEvent::Type::LookAt, "lookAt" }, { CutsceneEvent::Type::StopLooking, "stopLooking" },
			{ CutsceneEvent::Type::Morph, "morph" }, { CutsceneEvent::Type::Sound, "sound" },
			{ CutsceneEvent::Type::StopSound, "stopSound" }, { CutsceneEvent::Type::Subtitle, "subtitle" },
			{ CutsceneEvent::Type::Show, "show" }, { CutsceneEvent::Type::Hide, "hide" },
			{ CutsceneEvent::Type::Expression, "expression" }, { CutsceneEvent::Type::Talk, "talk" },
			{ CutsceneEvent::Type::Eyes, "eyes" } })
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(CutsceneEvent, time, type, entity, target, name, position, rotation, value,
			duration, fade, loop)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Cutscene, name, duration, playOnStart, skippable, letterbox, letterboxSize, hideUI,
			blockInput, fadeIn, fadeOut, camera, events)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(SurfaceMaterial,
			color, roughness, metallic, transmission, ior, attenuationColor, attenuationDistance, emission, emissionStrength, emissionMap)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(SurfaceTextures,
			albedo, normal, roughness, metallic, occlusion, displacement, normalGreenUp, invertDisplacement)
		NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(TreeLook,
			bark, leaf, barkTint, leafTint, barkRoughness, leafRoughness, alphaCutoff, fruitColor, fruitRoughness)

		namespace RayTracing {

			using Scene = MainRayTracingScene;

			// Behaviour tree files (BehaviorTrees/*.bt.json): { "root": node }
			bool MainRayTracingScene::LoadBehaviorTree(const std::string& file, Fox::Scene::BehaviorNode& root, std::string& problem) {
				std::ifstream in(file);
				if (!in) {
					problem = file + ": not found";
					return false;
				}
				try {
					const nlohmann::json j = nlohmann::json::parse(in);
					root = j.contains("root") ? j.at("root").get<Fox::Scene::BehaviorNode>() : j.get<Fox::Scene::BehaviorNode>();
					return true;
				}
				catch (const std::exception& error) {
					problem = file + ": " + error.what();
					return false;
				}
			}

			bool MainRayTracingScene::SaveBehaviorTree(const std::string& file, const Fox::Scene::BehaviorNode& root, std::string& problem) {
				try {
					const std::filesystem::path path(file);
					if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path());
					std::ofstream out(file, std::ios::binary);
					if (!out) {
						problem = file + ": cannot write";
						return false;
					}
					nlohmann::json j;
					j["root"] = root;
					out << j.dump(4) << "\n";
					return true;
				}
				catch (const std::exception& error) {
					problem = file + ": " + error.what();
					return false;
				}
			}

			NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Scene::Fog, enabled, density, falloff, baseHeight, color, anisotropy)
			NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Scene::Clouds, enabled, bottom, top, coverage, density, size, wind, anisotropy, albedo, shadows)
			NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Scene::PhysicsLayers, names, collides)
			NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Scene::UICanvas, referenceWidth, referenceHeight, match)
			NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Scene::CullingGrid, enabled, mode, player, show, originX, originZ, cellSizeX, cellSizeZ, columns, rows,
				viewDistance, margin, keepOutside, editorLimit, editorDistance, showTimes)
			NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Scene::MouseCursor, image, hotspotX, hotspotY, size, scaleWithUI)
			NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Scene::TimeOfDay, enabled, hour, dayLength, runInEditor, latitude, dayOfYear, north,
				sun, sunIntensity, sunColor, moonIntensity, moonColor, nightSky, nightTint, twilightTint, nightExposure)
			NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Scene::Environment,
				ground, terrain, groundHeight, groundMaterial, fog, clouds, layers, image, windDirection, ui, cullingGrid, cursor, timeOfDay,
				environmentMap, environmentIntensity)
			NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(Scene::CameraPose, position, target)

			namespace {
				const int FILE_VERSION = 4;

				using Fox::ECS::Entity;
				using Fox::Scene::SceneGraph;
				using Fox::Scene::MeshComponent;
				using Fox::Scene::TransformComponent;
				using Fox::Scene::LightComponent;

				json TransformToJson(const RayTracingScene::ObjectTransform& transform) {
					return {
						{ "position", transform.position },
						{ "rotation", glm::degrees(glm::eulerAngles(transform.rotation)) },
						{ "scale", transform.scale },
					};
				}

				RayTracingScene::ObjectTransform TransformFromJson(const json& j) {
					RayTracingScene::ObjectTransform transform;
					if (!j.is_object()) {
						return transform;
					}
					transform.position = j.value("position", transform.position);
					transform.rotation = glm::quat(glm::radians(j.value("rotation", glm::vec3(0.0f))));
					transform.scale = j.value("scale", transform.scale);
					return transform;
				}

				const char* MeshTypeKey(MeshComponent::Type type) {
					switch (type) {
					case MeshComponent::Type::Model: return "model";
					case MeshComponent::Type::Sphere: return "sphere";
					case MeshComponent::Type::Cube: return "cube";
					case MeshComponent::Type::Plane: return "plane";
					case MeshComponent::Type::Cylinder: return "cylinder";
					case MeshComponent::Type::Cone: return "cone";
					default: return "tree";
					}
				}

				// Trees are saved once each in "treeAssets", and tree meshes refer to them by index: entities that
				// share a tree (its instances) share it again when loaded
				struct TreeAssets {
					std::unordered_map<const Fox::Scene::Tree*, int> ids; // Saving
					json list = json::array();
					std::vector<std::shared_ptr<Fox::Scene::Tree>> loaded; // Loading
				};
				TreeAssets* treeAssets = nullptr; // While a file is saved or loaded

				json TreeToJson(const Fox::Scene::Tree& tree) {
					return { { "shape", tree.shape }, { "look", tree.look }, { "wind", tree.wind }, { "growth", tree.growth } };
				}

				std::shared_ptr<Fox::Scene::Tree> TreeFromJson(const json& j) {
					auto tree = std::make_shared<Fox::Scene::Tree>();
					tree->shape = j.value("shape", Fox::Graphics::Geometry::TreeSettings{});
					tree->look = j.value("look", Fox::Scene::TreeLook{});
					tree->wind = j.value("wind", Fox::Animation::WindSkeleton::Settings{});
					tree->growth = j.value("growth", Fox::Animation::TreeGrowth{});
					return tree;
				}

				json MeshToJson(const MeshComponent& mesh) {
					json j = { { "type", MeshTypeKey(mesh.type) }, { "enabled", mesh.enabled } };
					if (mesh.wireframe) {
						j["wireframe"] = true;
					}
					if (mesh.outlineStrength > 0.0f) {
						j["outline"] = { { "color", mesh.outlineColor }, { "strength", mesh.outlineStrength }, { "width", mesh.outlineWidth } };
					}
					switch (mesh.type) {
					case MeshComponent::Type::Model:
						j["file"] = mesh.file;
						j["displacement"] = mesh.displacement;
						break;
					case MeshComponent::Type::Sphere:
						j["radius"] = mesh.radius;
						j["material"] = mesh.material;
						break;
					case MeshComponent::Type::Cube:
					case MeshComponent::Type::Plane:
					case MeshComponent::Type::Cylinder:
					case MeshComponent::Type::Cone:
						if (mesh.type == MeshComponent::Type::Cube || mesh.type == MeshComponent::Type::Plane) {
							j["size"] = mesh.size;
						}
						else {
							j["radius"] = mesh.radius;
							j["height"] = mesh.height;
						}
						j["tiled"] = mesh.tiled;
						j["tileSize"] = mesh.tileSize;
						j["material"] = mesh.material;
						break;
					case MeshComponent::Type::Tree:
						if (mesh.tree && treeAssets) {
							auto [it, added] = treeAssets->ids.emplace(mesh.tree.get(), static_cast<int>(treeAssets->list.size()));
							if (added) {
								treeAssets->list.push_back(TreeToJson(*mesh.tree));
							}
							j["asset"] = it->second;
						}
						else if (mesh.tree) {
							j.update(TreeToJson(*mesh.tree));
						}
						break;
					}
					// Surface detail: only when there is some
					if (mesh.detail.Active() && mesh.type != MeshComponent::Type::Tree) {
						const auto& d = mesh.detail;
						j["detail"] = { { "iterations", d.iterations }, { "smoothing", d.smoothing }, { "strength", d.strength },
							{ "heightMap", d.heightMap }, { "midlevel", d.midlevel }, { "tiling", d.tiling } };
					}
					return j;
				}

				MeshComponent MeshFromJson(const json& j) {
					MeshComponent mesh;
					mesh.enabled = j.value("enabled", true);
					mesh.wireframe = j.value("wireframe", false);
					if (const auto outline = j.find("outline"); outline != j.end() && outline->is_object()) {
						mesh.outlineColor = outline->value("color", mesh.outlineColor);
						mesh.outlineStrength = outline->value("strength", 1.0f);
						mesh.outlineWidth = outline->value("width", mesh.outlineWidth);
					}
					const std::string type = j.value("type", std::string("model"));
					if (type == "sphere") {
						mesh.type = MeshComponent::Type::Sphere;
						mesh.radius = j.value("radius", 1.0f);
						mesh.material = j.value("material", Fox::Scene::SurfaceMaterial{});
					}
					else if (type == "cube" || type == "plane" || type == "cylinder" || type == "cone") {
						mesh.type = type == "cube" ? MeshComponent::Type::Cube : type == "plane" ? MeshComponent::Type::Plane
							: type == "cylinder" ? MeshComponent::Type::Cylinder : MeshComponent::Type::Cone;
						MainRayTracingScene::SetShapeDefaults(mesh);
						mesh.size = j.value("size", mesh.size);
						mesh.radius = j.value("radius", mesh.radius);
						mesh.height = j.value("height", mesh.height);
						mesh.tiled = j.value("tiled", false);
						mesh.tileSize = j.value("tileSize", 1.0f);
						mesh.material = j.value("material", Fox::Scene::SurfaceMaterial{});
					}
					else if (type == "tree") {
						mesh.type = MeshComponent::Type::Tree;
						const int asset = j.value("asset", -1);
						if (treeAssets && asset >= 0 && asset < static_cast<int>(treeAssets->loaded.size())) {
							mesh.tree = treeAssets->loaded[asset]; // Shared: an instance
						}
						else {
							mesh.tree = TreeFromJson(j); // Version 3 and before: its own tree, in place
						}
					}
					else {
						mesh.type = MeshComponent::Type::Model;
						mesh.file = j.value("file", std::string());
						mesh.displacement = j.value("displacement", false);
					}
					if (j.contains("detail") && j["detail"].is_object() && mesh.type != MeshComponent::Type::Tree) {
						const json& d = j["detail"];
						mesh.detail.iterations = std::clamp(d.value("iterations", 0), 0, Fox::Graphics::Geometry::SurfaceDetail::MAX_ITERATIONS);
						mesh.detail.smoothing = d.value("smoothing", 0.0f);
						mesh.detail.strength = d.value("strength", 0.0f);
						mesh.detail.heightMap = d.value("heightMap", std::string());
						mesh.detail.midlevel = d.value("midlevel", 0.5f);
						mesh.detail.tiling = d.value("tiling", 1.0f);
					}
					return mesh;
				}

				json LightToJson(const LightComponent& light) {
					const char* types[] = { "directional", "point", "spot", "area" };
					json j = {
						{ "type", types[static_cast<int>(light.type)] },
						{ "enabled", light.enabled },
						{ "color", light.color },
						{ "intensity", light.intensity },
					};
					if (light.type == LightComponent::Type::Directional) {
						j["angularRadius"] = light.angularRadius;
					}
					else if (light.type == LightComponent::Type::Area) {
						j["size"] = light.size;
						j["twoSided"] = light.twoSided;
					}
					else {
						j["radius"] = light.radius;
					}
					if (light.type == LightComponent::Type::Spot) {
						j["innerConeAngle"] = light.innerConeAngle;
						j["outerConeAngle"] = light.outerConeAngle;
					}
					return j;
				}

				LightComponent LightFromJson(const json& j) {
					LightComponent light;
					const std::string type = j.value("type", std::string("directional"));
					light.type = type == "point" ? LightComponent::Type::Point : type == "spot" ? LightComponent::Type::Spot
						: type == "area" ? LightComponent::Type::Area : LightComponent::Type::Directional;
					light.size = j.value("size", light.size);
					light.twoSided = j.value("twoSided", light.twoSided);
					light.enabled = j.value("enabled", light.enabled);
					light.color = j.value("color", light.color);
					light.intensity = j.value("intensity", light.intensity);
					light.angularRadius = j.value("angularRadius", light.angularRadius);
					light.radius = j.value("radius", light.radius);
					light.innerConeAngle = j.value("innerConeAngle", light.innerConeAngle);
					light.outerConeAngle = j.value("outerConeAngle", light.outerConeAngle);
					return light;
				}

				json PhysicsToJson(const Fox::Scene::PhysicsComponent& body) {
					return json{
						{ "enabled", body.enabled }, { "motion", static_cast<int>(body.motion) }, { "shape", static_cast<int>(body.shape) },
						{ "halfExtents", body.halfExtents }, { "radius", body.radius }, { "halfHeight", body.halfHeight }, { "center", body.center },
						{ "mass", body.mass }, { "density", body.density }, { "friction", body.friction }, { "restitution", body.restitution },
						{ "linearDamping", body.linearDamping }, { "angularDamping", body.angularDamping }, { "continuous", body.continuous },
						{ "floats", body.floats }, { "waterDrag", body.waterDrag }, { "layer", body.layer }, { "trigger", body.trigger },
					};
				}

				Fox::Scene::PhysicsComponent PhysicsFromJson(const json& j) {
					Fox::Scene::PhysicsComponent body;
					body.enabled = j.value("enabled", body.enabled);
					body.motion = static_cast<Fox::Scene::PhysicsComponent::Motion>(std::clamp(j.value("motion", 1), 0, 2));
					body.shape = static_cast<Fox::Scene::PhysicsComponent::Shape>(std::clamp(j.value("shape", 0), 0, 5));
					body.halfExtents = j.value("halfExtents", body.halfExtents);
					body.radius = j.value("radius", body.radius);
					body.halfHeight = j.value("halfHeight", body.halfHeight);
					body.center = j.value("center", body.center);
					body.mass = j.value("mass", body.mass);
					body.density = j.value("density", body.density);
					body.friction = j.value("friction", body.friction);
					body.restitution = j.value("restitution", body.restitution);
					body.linearDamping = j.value("linearDamping", body.linearDamping);
					body.angularDamping = j.value("angularDamping", body.angularDamping);
					body.continuous = j.value("continuous", body.continuous);
					body.floats = j.value("floats", body.floats);
					body.waterDrag = j.value("waterDrag", body.waterDrag);
					body.layer = std::clamp(j.value("layer", 0), 0, Fox::Scene::PhysicsWorld::LAYER_COUNT - 1);
					body.trigger = j.value("trigger", false);
					return body;
				}

				json NavAgentToJson(const Fox::Scene::NavAgentComponent& nav) {
					json j{
						{ "enabled", nav.enabled }, { "speed", nav.speed }, { "turnRate", nav.turnRate }, { "radius", nav.radius },
						{ "height", nav.height }, { "maxSlope", nav.maxSlope }, { "maxStep", nav.maxStep },
						{ "maxWaterDepth", nav.maxWaterDepth }, { "cellSize", nav.cellSize }, { "forward", static_cast<int>(nav.forward) },
						{ "alignToGround", nav.alignToGround },
					};
					if (nav.hasTarget) {
						j["target"] = nav.target;
					}
					return j;
				}

				Fox::Scene::NavAgentComponent NavAgentFromJson(const json& j) {
					Fox::Scene::NavAgentComponent nav;
					nav.enabled = j.value("enabled", nav.enabled);
					nav.speed = j.value("speed", nav.speed);
					nav.turnRate = j.value("turnRate", nav.turnRate);
					nav.radius = j.value("radius", nav.radius);
					nav.height = j.value("height", nav.height);
					nav.maxSlope = j.value("maxSlope", nav.maxSlope);
					nav.maxStep = j.value("maxStep", nav.maxStep);
					nav.maxWaterDepth = j.value("maxWaterDepth", nav.maxWaterDepth);
					nav.cellSize = j.value("cellSize", nav.cellSize);
					nav.forward = static_cast<Fox::Scene::NavAgentComponent::Forward>(std::clamp(j.value("forward", 0), 0, 3));
					nav.alignToGround = j.value("alignToGround", nav.alignToGround);
					if (j.contains("target")) {
						nav.target = j.value("target", nav.target);
						nav.hasTarget = true;
					}
					return nav;
				}

				json WaterToJson(const Fox::Scene::WaterComponent& water) {
					return {
						{ "enabled", water.enabled }, { "size", water.size }, { "cellSize", water.cellSize },
						{ "color", water.color }, { "clarity", water.clarity }, { "roughness", water.roughness }, { "ripples", water.ripples }, { "waves", water.waves },
						{ "viscosity", water.viscosity }, { "friction", water.friction },
						{ "windSpeed", water.windSpeed }, { "windDirection", water.windDirection }, { "gust", water.gust },
						{ "rain", water.rain }, { "dropSize", water.dropSize }, { "dropStrength", water.dropStrength },
						{ "splashOnClick", water.splashOnClick },
						{ "current", water.current }, { "inflow", water.inflow }, { "outflow", water.outflow },
						{ "inflowRise", water.inflowRise }, { "outflowDrop", water.outflowDrop }, { "flowRadius", water.flowRadius },
						{ "foam", water.foam }, { "foamLifetime", water.foamLifetime }, { "spray", water.spray },
						{ "dropletSize", water.dropletSize }, { "sprayDroplets", water.sprayDroplets },
						{ "alwaysUpdate", water.alwaysUpdate },
					};
				}

				Fox::Scene::WaterComponent WaterFromJson(const json& j) {
					Fox::Scene::WaterComponent water;
					water.enabled = j.value("enabled", water.enabled);
					water.size = j.value("size", water.size);
					water.cellSize = j.value("cellSize", water.cellSize);
					water.color = j.value("color", water.color);
					water.clarity = j.value("clarity", water.clarity);
					water.roughness = j.value("roughness", water.roughness);
					water.ripples = j.value("ripples", water.ripples);
					water.waves = j.value("waves", water.waves);
					water.viscosity = j.value("viscosity", water.viscosity);
					water.friction = j.value("friction", water.friction);
					water.windSpeed = j.value("windSpeed", water.windSpeed);
					water.windDirection = j.value("windDirection", water.windDirection);
					water.gust = j.value("gust", water.gust);
					water.rain = j.value("rain", water.rain);
					water.dropSize = j.value("dropSize", water.dropSize);
					water.dropStrength = j.value("dropStrength", water.dropStrength);
					water.splashOnClick = j.value("splashOnClick", water.splashOnClick);
					water.current = j.value("current", water.current);
					water.inflow = j.value("inflow", water.inflow);
					water.outflow = j.value("outflow", water.outflow);
					water.inflowRise = j.value("inflowRise", water.inflowRise);
					water.outflowDrop = j.value("outflowDrop", water.outflowDrop);
					water.flowRadius = j.value("flowRadius", water.flowRadius);
					water.foam = j.value("foam", water.foam);
					water.foamLifetime = j.value("foamLifetime", water.foamLifetime);
					water.spray = j.value("spray", water.spray);
					water.dropletSize = j.value("dropletSize", water.dropletSize);
					water.sprayDroplets = j.value("sprayDroplets", water.sprayDroplets);
					water.alwaysUpdate = j.value("alwaysUpdate", water.alwaysUpdate);
					return water;
				}

				// How each component type is saved: under "components", by its key. A component type that is saved
				// gets an entry here (see Scene/ECS/Components.h).
				struct ComponentSerializer {
					const char* key;
					// Writes the entity's component into j; false when it has none
					std::function<bool(const SceneGraph&, Entity, json&)> save;
					// Gives the entity the component read from j
					std::function<void(SceneGraph&, Entity, const json&)> load;
				};

				const ComponentSerializer COMPONENT_SERIALIZERS[] = {
					{
						"transform",
						[](const SceneGraph& graph, Entity entity, json& j) {
							if (!graph.HasTransform(entity)) {
								return false;
							}
							j = TransformToJson(graph.GetLocalTransform(entity));
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<TransformComponent>(entity, TransformComponent{ TransformFromJson(j) });
						},
					},
					{
						"mesh",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const MeshComponent* mesh = graph.GetRegistry().TryGet<MeshComponent>(entity);
							if (!mesh) {
								return false;
							}
							j = MeshToJson(*mesh);
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<MeshComponent>(entity, MeshFromJson(j));
						},
					},
					{
						"light",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const LightComponent* light = graph.GetRegistry().TryGet<LightComponent>(entity);
							if (!light) {
								return false;
							}
							j = LightToJson(*light);
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<LightComponent>(entity, LightFromJson(j));
						},
					},
					{
						"water",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::WaterComponent* water = graph.GetRegistry().TryGet<Fox::Scene::WaterComponent>(entity);
							if (!water) {
								return false;
							}
							j = WaterToJson(*water);
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::WaterComponent>(entity, WaterFromJson(j));
						},
					},
					{
						"physics",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::PhysicsComponent* body = graph.GetRegistry().TryGet<Fox::Scene::PhysicsComponent>(entity);
							if (!body) {
								return false;
							}
							j = PhysicsToJson(*body);
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::PhysicsComponent>(entity, PhysicsFromJson(j));
						},
					},
					{
						"prefab",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::PrefabComponent* prefab = graph.GetRegistry().TryGet<Fox::Scene::PrefabComponent>(entity);
							if (!prefab) {
								return false;
							}
							json overrides = json::object();
							for (const auto& [key, value] : prefab->overrides) {
								overrides[key] = json::parse(value, nullptr, false);
							}
							j = { { "file", prefab->file }, { "overrides", overrides } };
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							Fox::Scene::PrefabComponent prefab;
							prefab.file = j.value("file", std::string());
							const json overrides = j.value("overrides", json::object()); // Kept: items() refers to it
							for (const auto& [key, value] : overrides.items()) {
								prefab.overrides[key] = value.dump();
							}
							graph.GetRegistry().Add<Fox::Scene::PrefabComponent>(entity, std::move(prefab));
						},
					},
					{
						"script",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::ScriptComponent* component = graph.GetRegistry().TryGet<Fox::Scene::ScriptComponent>(entity);
							if (!component) {
								return false;
							}
							json list = json::array();
							for (const auto& entry : component->scripts) {
								list.push_back({ { "class", entry.className }, { "fields", entry.fields } });
							}
							j = { { "enabled", component->enabled }, { "scripts", list } };
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							Fox::Scene::ScriptComponent component;
							component.enabled = j.value("enabled", true);
							for (const json& entry : j.value("scripts", json::array())) {
								Fox::Scene::ScriptComponent::Entry script;
								script.className = entry.value("class", std::string());
								script.fields = entry.value("fields", std::map<std::string, std::string>());
								component.scripts.push_back(std::move(script));
							}
							graph.GetRegistry().Add<Fox::Scene::ScriptComponent>(entity, std::move(component));
						},
					},
					{
						"text",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::TextComponent* text = graph.GetRegistry().TryGet<Fox::Scene::TextComponent>(entity);
							if (!text) return false;
							j = *text;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::TextComponent>(entity, j.get<Fox::Scene::TextComponent>());
						},
					},
					{
						"uiCanvas",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::UICanvasComponent* canvas = graph.GetRegistry().TryGet<Fox::Scene::UICanvasComponent>(entity);
							if (!canvas) return false;
							j = *canvas;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::UICanvasComponent>(entity, j.get<Fox::Scene::UICanvasComponent>());
						},
					},
					{
						"uiButton",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::UIButtonComponent* button = graph.GetRegistry().TryGet<Fox::Scene::UIButtonComponent>(entity);
							if (!button) return false;
							j = *button;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::UIButtonComponent>(entity, j.get<Fox::Scene::UIButtonComponent>());
						},
					},
					{
						"uiDraggable",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::UIDraggableComponent* draggable = graph.GetRegistry().TryGet<Fox::Scene::UIDraggableComponent>(entity);
							if (!draggable) return false;
							j = *draggable;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::UIDraggableComponent>(entity, j.get<Fox::Scene::UIDraggableComponent>());
						},
					},
					{
						"uiStateMachine",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::UIStateMachineComponent* machine = graph.GetRegistry().TryGet<Fox::Scene::UIStateMachineComponent>(entity);
							if (!machine) return false;
							j = *machine;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::UIStateMachineComponent>(entity, j.get<Fox::Scene::UIStateMachineComponent>());
						},
					},
					{
						"uiAnimation",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::UIAnimationComponent* animation = graph.GetRegistry().TryGet<Fox::Scene::UIAnimationComponent>(entity);
							if (!animation) return false;
							j = *animation;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::UIAnimationComponent>(entity, j.get<Fox::Scene::UIAnimationComponent>());
						},
					},
					{
						"sprite",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::SpriteComponent* sprite = graph.GetRegistry().TryGet<Fox::Scene::SpriteComponent>(entity);
							if (!sprite) return false;
							j = *sprite;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::SpriteComponent>(entity, j.get<Fox::Scene::SpriteComponent>());
						},
					},
					{
						"particles",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::ParticleComponent* particles = graph.GetRegistry().TryGet<Fox::Scene::ParticleComponent>(entity);
							if (!particles) {
								return false;
							}
							j = *particles;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::ParticleComponent>(entity, j.get<Fox::Scene::ParticleComponent>());
						},
					},
					{
						"cloth",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::ClothComponent* cloth = graph.GetRegistry().TryGet<Fox::Scene::ClothComponent>(entity);
							if (!cloth) {
								return false;
							}
							j = *cloth;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::ClothComponent>(entity, j.get<Fox::Scene::ClothComponent>());
						},
					},
					{
						"clutter",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::ClutterComponent* clutter = graph.GetRegistry().TryGet<Fox::Scene::ClutterComponent>(entity);
							if (!clutter) {
								return false;
							}
							j = *clutter;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::ClutterComponent>(entity, j.get<Fox::Scene::ClutterComponent>());
						},
					},
					{
						"pathFollower",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::PathFollowerComponent* path = graph.GetRegistry().TryGet<Fox::Scene::PathFollowerComponent>(entity);
							if (!path) {
								return false;
							}
							j = *path;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::PathFollowerComponent>(entity, j.get<Fox::Scene::PathFollowerComponent>());
						},
					},
					{
						"terrainPath",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::TerrainPathComponent* path = graph.GetRegistry().TryGet<Fox::Scene::TerrainPathComponent>(entity);
							if (!path) {
								return false;
							}
							j = *path;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::TerrainPathComponent>(entity, j.get<Fox::Scene::TerrainPathComponent>());
						},
					},
					{
						"behaviorTree",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::BehaviorTreeComponent* tree = graph.GetRegistry().TryGet<Fox::Scene::BehaviorTreeComponent>(entity);
							if (!tree) {
								return false;
							}
							j = *tree;
							if (!tree->file.empty()) j.erase("root"); // The tree is in its file
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::BehaviorTreeComponent>(entity, j.get<Fox::Scene::BehaviorTreeComponent>());
						},
					},
					{
						"flock",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::FlockComponent* flock = graph.GetRegistry().TryGet<Fox::Scene::FlockComponent>(entity);
							if (!flock) {
								return false;
							}
							j = *flock;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::FlockComponent>(entity, j.get<Fox::Scene::FlockComponent>());
						},
					},
					{
						"sound",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::SoundComponent* sound = graph.GetRegistry().TryGet<Fox::Scene::SoundComponent>(entity);
							if (!sound) {
								return false;
							}
							j = *sound;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::SoundComponent>(entity, j.get<Fox::Scene::SoundComponent>());
						},
					},
					{
						"decal",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::DecalComponent* decal = graph.GetRegistry().TryGet<Fox::Scene::DecalComponent>(entity);
							if (!decal) return false;
							j = *decal;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::DecalComponent>(entity, j.get<Fox::Scene::DecalComponent>());
						},
					},
					{
						"material",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::MaterialComponent* material = graph.GetRegistry().TryGet<Fox::Scene::MaterialComponent>(entity);
							if (!material) return false;
							j = *material;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::MaterialComponent>(entity, j.get<Fox::Scene::MaterialComponent>());
						},
					},
					{
						"animator",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::AnimatorComponent* animator = graph.GetRegistry().TryGet<Fox::Scene::AnimatorComponent>(entity);
							if (!animator) return false;
							j = *animator;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::AnimatorComponent>(entity, j.get<Fox::Scene::AnimatorComponent>());
						},
					},
					{
						"ik",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::IKComponent* ik = graph.GetRegistry().TryGet<Fox::Scene::IKComponent>(entity);
							if (!ik) return false;
							j = *ik;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::IKComponent>(entity, j.get<Fox::Scene::IKComponent>());
						},
					},
					{
						"morph",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::MorphComponent* morph = graph.GetRegistry().TryGet<Fox::Scene::MorphComponent>(entity);
							if (!morph) return false;
							j = *morph;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::MorphComponent>(entity, j.get<Fox::Scene::MorphComponent>());
						},
					},
					{
						"face",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::FaceComponent* face = graph.GetRegistry().TryGet<Fox::Scene::FaceComponent>(entity);
							if (!face) return false;
							j = *face;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::FaceComponent>(entity, j.get<Fox::Scene::FaceComponent>());
						},
					},
					{
						"foliage",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::FoliageComponent* foliage = graph.GetRegistry().TryGet<Fox::Scene::FoliageComponent>(entity);
							if (!foliage) return false;
							j = *foliage;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::FoliageComponent>(entity, j.get<Fox::Scene::FoliageComponent>());
						},
					},
					{
						"destructible",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::DestructibleComponent* destructible = graph.GetRegistry().TryGet<Fox::Scene::DestructibleComponent>(entity);
							if (!destructible) return false;
							j = *destructible;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::DestructibleComponent>(entity, j.get<Fox::Scene::DestructibleComponent>());
						},
					},
					{
						"camera",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::CameraComponent* camera = graph.GetRegistry().TryGet<Fox::Scene::CameraComponent>(entity);
							if (!camera) {
								return false;
							}
							j = *camera;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::CameraComponent>(entity, j.get<Fox::Scene::CameraComponent>());
						},
					},
					{
						"volume",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::VolumeComponent* volume = graph.GetRegistry().TryGet<Fox::Scene::VolumeComponent>(entity);
							if (!volume) {
								return false;
							}
							j = *volume;
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::VolumeComponent>(entity, j.get<Fox::Scene::VolumeComponent>());
						},
					},
					{
						"navAgent",
						[](const SceneGraph& graph, Entity entity, json& j) {
							const Fox::Scene::NavAgentComponent* nav = graph.GetRegistry().TryGet<Fox::Scene::NavAgentComponent>(entity);
							if (!nav) {
								return false;
							}
							j = NavAgentToJson(*nav);
							return true;
						},
						[](SceneGraph& graph, Entity entity, const json& j) {
							graph.GetRegistry().Add<Fox::Scene::NavAgentComponent>(entity, NavAgentFromJson(j));
						},
					},
				};

				// Before version 3: the environment's sun, as an entity
				void SunFromEnvironment(const json& environment, SceneGraph& graph) {
					if (!environment.is_object()) {
						MainRayTracingScene::CreateSun(graph);
						return;
					}
					if (!environment.value("sun", true)) {
						return;
					}
					MainRayTracingScene::Sun sun;
					sun.direction = environment.value("sunDirection", sun.direction);
					sun.color = environment.value("sunColor", sun.color);
					sun.intensity = environment.value("sunIntensity", sun.intensity);
					sun.angularRadius = environment.value("sunAngularRadius", sun.angularRadius);
					MainRayTracingScene::CreateSun(graph, sun);
				}

				// The entities to save, depth first: those under a prefab instance come from its prefab, so they are
				// left out (the instance itself is saved: its link, transform and overrides). root: only its subtree,
				// itself included even if it is an instance.
				std::vector<Entity> SavedEntities(const SceneGraph& graph, Entity root = {}) {
					const std::vector<Entity> all = root.IsNull() ? graph.DepthFirst() : graph.Subtree(root);
					std::vector<Entity> saved;
					std::vector<Entity> instances;
					for (Entity entity : all) {
						bool inside = false;
						for (Entity instance : instances) {
							if (graph.IsAncestorOf(instance, entity)) {
								inside = true;
								break;
							}
						}
						if (inside) {
							continue;
						}
						saved.push_back(entity);
						if (entity != root && graph.GetRegistry().Has<Fox::Scene::PrefabComponent>(entity)) {
							instances.push_back(entity);
						}
					}
					return saved;
				}

				json EntitiesToJson(const SceneGraph& graph, Entity root = {}) {
					const std::vector<Entity> entities = SavedEntities(graph, root);
					std::unordered_map<Entity, int> indices;
					for (size_t i = 0; i < entities.size(); i++) {
						indices[entities[i]] = static_cast<int>(i);
					}

					json list = json::array();
					for (Entity entity : entities) {
						json entry = { { "name", graph.GetName(entity) }, { "active", graph.IsActive(entity) } };
						const Entity parent = graph.GetParent(entity);
						entry["parent"] = graph.IsValid(parent) && indices.count(parent) ? indices.at(parent) : -1;
						json components = json::object();
						// An instance (other than the one saved as a prefab): its link and transform; the rest is its
						// prefab's, with its overrides
						const bool instance = entity != root && graph.GetRegistry().Has<Fox::Scene::PrefabComponent>(entity);
						for (const ComponentSerializer& serializer : COMPONENT_SERIALIZERS) {
							if (instance && std::string(serializer.key) != "transform" && std::string(serializer.key) != "prefab") {
								continue;
							}
							json component;
							if (serializer.save(graph, entity, component)) {
								components[serializer.key] = std::move(component);
							}
						}
						entry["components"] = std::move(components);
						list.push_back(std::move(entry));
					}
					return list;
				}

				void EntitiesFromJson(const json& list, SceneGraph& graph) {
					std::vector<Entity> created;
					for (const json& entry : list) {
						const int parentIndex = entry.value("parent", -1);
						const Entity parent = parentIndex >= 0 && parentIndex < static_cast<int>(created.size()) ? created[parentIndex] : Entity{};
						const Entity entity = graph.CreateEntity(entry.value("name", "Entity " + std::to_string(created.size() + 1)), parent);
						graph.SetActive(entity, entry.value("active", true));

						const json components = entry.value("components", json::object());
						graph.GetRegistry().Remove<TransformComponent>(entity); // Only when listed
						for (const ComponentSerializer& serializer : COMPONENT_SERIALIZERS) {
							if (components.contains(serializer.key)) {
								serializer.load(graph, entity, components.at(serializer.key));
							}
						}
						created.push_back(entity);
					}
				}

				// --- Prefabs ---

				// Each entry's path from the list's first entry: "" for it, "Child/Grandchild" below it (a name taken
				// twice among siblings gets "#2", "#3")
				std::vector<std::string> EntryPaths(const json& list) {
					std::vector<std::string> paths(list.size());
					std::map<std::pair<int, std::string>, int> seen;
					for (size_t i = 0; i < list.size(); i++) {
						const int parent = list[i].value("parent", -1);
						if (i == 0 || parent < 0 || parent >= static_cast<int>(i)) {
							paths[i] = "";
							continue;
						}
						std::string name = list[i].value("name", std::string());
						const int count = ++seen[{ parent, name }];
						if (count > 1) {
							name += "#" + std::to_string(count);
						}
						paths[i] = paths[parent].empty() ? name : paths[parent] + "/" + name;
					}
					return paths;
				}

				// Tree meshes written in place of their asset references, so instances and prefab compare as trees
				void InlineTrees(json& list, const json& assets) {
					for (json& entry : list) {
						json* components = entry.contains("components") ? &entry["components"] : nullptr;
						if (!components || !components->contains("mesh")) {
							continue;
						}
						json& mesh = (*components)["mesh"];
						const int asset = mesh.value("asset", -1);
						if (asset >= 0 && asset < static_cast<int>(assets.size())) {
							mesh.erase("asset");
							mesh.update(assets[asset]);
						}
					}
				}

				// Equal, with numbers within a rounding error (rotations go through Euler angles and back)
				bool Same(const json& a, const json& b) {
					if (a.is_number() && b.is_number()) {
						const double x = a.get<double>(), y = b.get<double>();
						return std::abs(x - y) <= 1e-4 * std::max({ 1.0, std::abs(x), std::abs(y) });
					}
					if (a.type() != b.type()) {
						return false;
					}
					if (a.is_array()) {
						if (a.size() != b.size()) return false;
						for (size_t i = 0; i < a.size(); i++) {
							if (!Same(a[i], b[i])) return false;
						}
						return true;
					}
					if (a.is_object()) {
						if (a.size() != b.size()) return false;
						for (const auto& [key, value] : a.items()) {
							if (!b.contains(key) || !Same(value, b.at(key))) return false;
						}
						return true;
					}
					return a == b;
				}

				// How actual (an instance's entities) differs from expected (its prefab's), by key (see PrefabComponent).
				// The first entry's transform and name are the instance's own; entities only one of them has are
				// not compared (an instance follows its prefab's structure).
				std::map<std::string, std::string> DiffEntities(const json& expected, const json& actual) {
					std::map<std::string, std::string> overrides;
					const std::vector<std::string> expectedPaths = EntryPaths(expected), actualPaths = EntryPaths(actual);
					std::map<std::string, const json*> byPath;
					for (size_t i = 0; i < expected.size(); i++) {
						byPath[expectedPaths[i]] = &expected[i];
					}
					for (size_t i = 0; i < actual.size(); i++) {
						const std::string& path = actualPaths[i];
						auto found = byPath.find(path);
						if (found == byPath.end()) {
							continue;
						}
						const json& e = *found->second;
						const json& a = actual[i];
						if (i > 0 && e.value("active", true) != a.value("active", true)) {
							overrides[path + "|@active"] = json(a.value("active", true)).dump();
						}
						const json ec = e.value("components", json::object()), ac = a.value("components", json::object());
						std::set<std::string> keys;
						for (const auto& [key, value] : ec.items()) keys.insert(key);
						for (const auto& [key, value] : ac.items()) keys.insert(key);
						for (const std::string& key : keys) {
							if (i == 0 && (key == "transform" || key == "prefab")) {
								continue;
							}
							const bool inE = ec.contains(key), inA = ac.contains(key);
							if (!inE) {
								overrides[path + "|" + key] = ac.at(key).dump();
							}
							else if (!inA) {
								overrides[path + "|" + key] = "null";
							}
							else if (ec.at(key).is_object() && ac.at(key).is_object()) {
								std::set<std::string> fields;
								for (const auto& [field, value] : ec.at(key).items()) fields.insert(field);
								for (const auto& [field, value] : ac.at(key).items()) fields.insert(field);
								for (const std::string& field : fields) {
									const json* ev = ec.at(key).contains(field) ? &ec.at(key).at(field) : nullptr;
									const json* av = ac.at(key).contains(field) ? &ac.at(key).at(field) : nullptr;
									if (!av) {
										overrides[path + "|" + key + "|" + field] = "null";
									}
									else if (!ev || !Same(*ev, *av)) {
										overrides[path + "|" + key + "|" + field] = av->dump();
									}
								}
							}
							else if (!Same(ec.at(key), ac.at(key))) {
								overrides[path + "|" + key] = ac.at(key).dump();
							}
						}
					}
					return overrides;
				}

				// The overrides written into a prefab's entity list (before it is made)
				void ApplyOverrides(json& list, const std::map<std::string, std::string>& overrides) {
					const std::vector<std::string> paths = EntryPaths(list);
					for (const auto& [key, text] : overrides) {
						const size_t bar = key.find('|');
						if (bar == std::string::npos) continue;
						const std::string path = key.substr(0, bar);
						std::string rest = key.substr(bar + 1);
						const size_t second = rest.find('|');
						const std::string component = rest.substr(0, second);
						const std::string field = second == std::string::npos ? std::string() : rest.substr(second + 1);
						const json value = json::parse(text, nullptr, false);
						for (size_t i = 0; i < list.size(); i++) {
							if (paths[i] != path) continue;
							json& entry = list[i];
							if (component == "@active") {
								entry["active"] = value.is_boolean() ? value.get<bool>() : true;
							}
							else if (field.empty()) {
								if (value.is_null()) entry["components"].erase(component);
								else entry["components"][component] = value;
							}
							else {
								json& c = entry["components"][component];
								if (!c.is_object()) c = json::object();
								if (value.is_null()) c.erase(field);
								else c[field] = value;
							}
							break;
						}
					}
				}

				// Version 1: lists of models, spheres and trees, each a root entity
				void Version1FromJson(const json& file, SceneGraph& graph) {
					auto add = [&](const std::string& name, const json& entry, MeshComponent mesh) {
						const Entity entity = graph.CreateEntity(name);
						graph.SetLocalTransform(entity, TransformFromJson(entry.value("transform", json::object())));
						graph.GetRegistry().Add<MeshComponent>(entity, std::move(mesh));
					};

					for (const json& entry : file.value("models", json::array())) {
						MeshComponent mesh;
						mesh.type = MeshComponent::Type::Model;
						mesh.file = entry.at("file").get<std::string>();
						mesh.displacement = entry.value("displacement", false);
						add(entry.value("name", std::filesystem::path(mesh.file).stem().string()), entry, std::move(mesh));
					}
					int spheres = 0;
					for (const json& entry : file.value("spheres", json::array())) {
						MeshComponent mesh;
						mesh.type = MeshComponent::Type::Sphere;
						mesh.radius = entry.value("radius", 1.0f);
						mesh.material = entry.value("material", Fox::Scene::SurfaceMaterial{});
						add(entry.value("name", "Sphere " + std::to_string(++spheres)), entry, std::move(mesh));
					}
					int trees = 0;
					for (const json& entry : file.value("trees", json::array())) {
						json tree = entry;
						tree["type"] = "tree";
						add(entry.value("name", "Tree " + std::to_string(++trees)), entry, MeshFromJson(tree));
					}
				}
			}

			bool MainRayTracingScene::SaveToFile(const std::string& path, const CameraPose& camera, std::string& error) {
				// While the game plays, the scene is saved as it was when play started
				const bool fromSnapshot = physicsPlaying && playScene;
				const bool away = fromSnapshot && playScene->switched; // The game is in another scene
				const Fox::Scene::Terrain& ground = away ? playScene->terrain : terrain;

				json file;
				file["version"] = FILE_VERSION;
				file["camera"] = camera;
				file["environment"] = fromSnapshot ? playScene->environment : environment;
				// The terrain's heights and blend map go in files of their own beside the scene file
				if (ground.IsCreated()) {
					json entry = ground.settings;
					const std::string base = std::filesystem::path(path).replace_extension("").generic_string();
					const std::string heightsFile = base + ".terrain-heights.bin";
					const std::string blendFile = base + ".terrain-blend.png";
					const std::filesystem::path target(path);
					if (target.has_parent_path()) {
						std::filesystem::create_directories(target.parent_path());
					}
					// One blend map per four layers: the first named "blend" (as before), all of them in "blendMaps"
					const std::vector<std::string> blendFiles = ground.BlendFiles(blendFile);
					if (!ground.SaveHeights(heightsFile, error) || !ground.SaveBlend(blendFiles, error)) {
						return false;
					}
					entry["heights"] = heightsFile;
					entry["blend"] = blendFile;
					entry["blendMaps"] = blendFiles;
					// Baked relief finer than the grid, when there is some
					if (!ground.GetDetailPatches().empty()) {
						const std::string detailFile = base + ".terrain-detail.bin";
						if (!ground.SaveDetail(detailFile, error)) {
							return false;
						}
						entry["detail"] = detailFile;
					}
					// Refined patches: their own finer grids
					if (!ground.GetFinePatches().empty()) {
						const std::string fineFile = base + ".terrain-fine.bin";
						if (!ground.SaveFine(fineFile, error)) {
							return false;
						}
						entry["fine"] = fineFile;
					}
					file["terrain"] = entry;
				}
				file["cameraPaths"] = away ? playScene->paths : cameraManager.GetPaths();
				file["activeCameraPath"] = away ? playScene->activePath : cameraManager.GetActivePath();
				file["cutscenes"] = away ? playScene->cutscenes : cutscenes;
				if (fromSnapshot) {
					file["entities"] = json::parse(playScene->entities);
					file["treeAssets"] = json::parse(playScene->treeAssets);
				}
				else {
					RefreshPrefabOverrides();
					TreeAssets assets;
					treeAssets = &assets;
					file["entities"] = EntitiesToJson(graph);
					treeAssets = nullptr;
					file["treeAssets"] = std::move(assets.list);
				}

				try {
					const std::filesystem::path target(path);
					if (target.has_parent_path()) {
						std::filesystem::create_directories(target.parent_path());
					}
					std::ofstream out(path);
					if (!out) {
						error = "Cannot write " + path;
						return false;
					}
					ShortenFloats(file);
					out << file.dump(2) << "\n";
					return true;
				}
				catch (const std::exception& e) {
					error = path + ": " + e.what();
					return false;
				}
			}

			// --- Play mode: the scene as it was when play started ---

			namespace {
				// Component values to put back on the same entities: fits(now, saved) says whether the component is
				// still the same thing (otherwise the scene is restored the slow way, from JSON); apply(now, value)
				// keeps what the renderer set up in `now` (placements) while value takes the rest from the snapshot
				template <typename T, typename Fits, typename Apply>
				std::function<bool(bool)> SnapshotOf(SceneGraph& graph, Fits fits, Apply apply) {
					std::vector<std::pair<Entity, T>> saved;
					graph.GetRegistry().Each<T>([&](Entity entity, T& component) { saved.emplace_back(entity, component); });
					return [&graph, saved = std::move(saved), fits, apply](bool doApply) {
						size_t now = 0;
						graph.GetRegistry().Each<T>([&](Entity, T&) { now++; });
						if (now != saved.size()) {
							return false;
						}
						for (const auto& [entity, component] : saved) {
							T* current = graph.IsValid(entity) ? graph.GetRegistry().TryGet<T>(entity) : nullptr;
							if (!current || !fits(*current, component)) {
								return false;
							}
							if (doApply) {
								T value = component;
								apply(*current, value);
								*current = std::move(value);
							}
						}
						return true;
					};
				}

				template <typename T>
				std::function<bool(bool)> SnapshotOf(SceneGraph& graph) {
					return SnapshotOf<T>(graph, [](const T&, const T&) { return true; }, [](const T&, T&) {});
				}
			}

			void MainRayTracingScene::TakePlaySnapshot() {
				auto snapshot = std::make_unique<PlaySnapshot>();
				RefreshPrefabOverrides();
				TreeAssets assets;
				treeAssets = &assets;
				const json entities = EntitiesToJson(graph);
				treeAssets = nullptr;
				snapshot->entities = entities.dump();
				snapshot->treeAssets = assets.list.dump();
				snapshot->trees.resize(assets.list.size());
				graph.GetRegistry().Each<MeshComponent>([&](Entity, MeshComponent& mesh) {
					if (mesh.tree) {
						auto found = assets.ids.find(mesh.tree.get());
						if (found != assets.ids.end()) {
							snapshot->trees[found->second] = mesh.tree;
						}
					}
				});
				snapshot->environment = environment;
				snapshot->order = graph.DepthFirst();
				for (size_t i = 0; i < snapshot->order.size(); i++) {
					if (graph.IsHiddenInEditor(snapshot->order[i])) {
						snapshot->hidden.emplace_back(i, graph.GetName(snapshot->order[i]));
					}
				}
				snapshot->rebuilds = rebuildCount;

				// The quick way back: values onto the same entities and components
				std::vector<std::tuple<Entity, std::string, bool>> names;
				for (Entity entity : snapshot->order) {
					names.emplace_back(entity, graph.GetName(entity), graph.IsActive(entity));
				}
				snapshot->restores.push_back([this, names = std::move(names)](bool apply) {
					if (apply) {
						for (const auto& [entity, name, active] : names) {
							graph.SetName(entity, name);
							graph.SetActive(entity, active);
						}
					}
					return true;
				});
				using namespace Fox::Scene;
				snapshot->restores.push_back(SnapshotOf<PhysicsComponent>(graph));
				snapshot->restores.push_back(SnapshotOf<VolumeComponent>(graph));
				snapshot->restores.push_back(SnapshotOf<CameraComponent>(graph));
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::DecalComponent>(graph));
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::MaterialComponent>(graph));
				// Destructibles: whole again (their pieces put back by the scene), placed as they are now
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::DestructibleComponent>(graph,
					[](const Fox::Scene::DestructibleComponent&, const Fox::Scene::DestructibleComponent&) { return true; },
					[](const Fox::Scene::DestructibleComponent& now, Fox::Scene::DestructibleComponent& value) {
						value.placed = now.placed; value.placedKey = now.placedKey; value.fracture = now.fracture; value.objects = now.objects;
						value.placedMatrix = glm::mat4(0.0f); value.shown = now.shown; value.problem = now.problem;
					}));
				// Animators: their settings as they were (scripts change speed); the player carries on, started over
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::AnimatorComponent>(graph,
					[](const Fox::Scene::AnimatorComponent&, const Fox::Scene::AnimatorComponent&) { return true; },
					[](const Fox::Scene::AnimatorComponent& now, Fox::Scene::AnimatorComponent& value) {
						value.player = now.player; value.loaded = now.loaded; value.loadedKey = now.loadedKey; value.problem = now.problem;
						value.started = false;
						value.stateMachine.runtime = {};
					}));
				// IK: its settings as they were (scripts set targets), started over
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::IKComponent>(graph,
					[](const Fox::Scene::IKComponent&, const Fox::Scene::IKComponent&) { return true; },
					[](const Fox::Scene::IKComponent&, Fox::Scene::IKComponent& value) { value.state = Fox::Scene::IKComponent::State{}; }));
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::MorphComponent>(graph));
				// Faces: as they were (the game changed expressions and made them talk), started over
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::FaceComponent>(graph,
					[](const Fox::Scene::FaceComponent&, const Fox::Scene::FaceComponent&) { return true; },
					[](const Fox::Scene::FaceComponent&, Fox::Scene::FaceComponent& value) { value.state = Fox::Scene::FaceComponent::State{}; }));
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::FoliageComponent>(graph,
					[](const Fox::Scene::FoliageComponent&, const Fox::Scene::FoliageComponent&) { return true; },
					[](const Fox::Scene::FoliageComponent&, Fox::Scene::FoliageComponent& value) {
						Fox::Scene::FoliageComponent settings;
						settings.enabled = value.enabled; settings.walkThrough = value.walkThrough; settings.strength = value.strength;
						settings.maxAngle = value.maxAngle; settings.frequency = value.frequency; settings.damping = value.damping;
						settings.margin = value.margin; settings.height = value.height; settings.maxChain = value.maxChain;
						value = std::move(settings); // The springs, branches and indices start over
					}));
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::TextComponent>(graph,
					[](const Fox::Scene::TextComponent&, const Fox::Scene::TextComponent&) { return true; },
					[](const Fox::Scene::TextComponent&, Fox::Scene::TextComponent& value) { value.placed = false; }));
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::SpriteComponent>(graph));
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::UIAnimationComponent>(graph));
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::UIStateMachineComponent>(graph));
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::UIButtonComponent>(graph));
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::UIDraggableComponent>(graph));
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::UICanvasComponent>(graph,
					[](const Fox::Scene::UICanvasComponent&, const Fox::Scene::UICanvasComponent&) { return true; },
					[](const Fox::Scene::UICanvasComponent&, Fox::Scene::UICanvasComponent& value) { value.placed = false; value.drawnHash = 0; }));
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::ParticleComponent>(graph,
					[](const Fox::Scene::ParticleComponent&, const Fox::Scene::ParticleComponent&) { return true; },
					[](const Fox::Scene::ParticleComponent&, Fox::Scene::ParticleComponent& value) { value.placed = false; value.particles.clear(); }));
				// Cloth: back to its rest shape, whole again (same surface: no rebuild)
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::ClothComponent>(graph,
					[](const Fox::Scene::ClothComponent&, const Fox::Scene::ClothComponent&) { return true; },
					[](const Fox::Scene::ClothComponent& now, Fox::Scene::ClothComponent& value) {
						value.placed = now.placed; value.placedKey = now.placedKey; value.surface = now.surface;
						value.simulation = now.simulation; value.hidden = now.hidden; value.problem = now.problem; value.reset = true;
					}));
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::ClutterComponent>(graph,
					[](const Fox::Scene::ClutterComponent&, const Fox::Scene::ClutterComponent&) { return true; },
					[](const Fox::Scene::ClutterComponent&, Fox::Scene::ClutterComponent& value) { value.placed = false; }));
				// Path followers start from their start again; flocks gather afresh around their leaders
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::PathFollowerComponent>(graph,
					[](const Fox::Scene::PathFollowerComponent&, const Fox::Scene::PathFollowerComponent&) { return true; },
					[](const Fox::Scene::PathFollowerComponent&, Fox::Scene::PathFollowerComponent& value) { value.started = false; value.roll = 0.0f; }));
				// Behaviour trees start afresh (their blackboards and running nodes as they were)
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::BehaviorTreeComponent>(graph,
					[](const Fox::Scene::BehaviorTreeComponent&, const Fox::Scene::BehaviorTreeComponent&) { return true; },
					[](const Fox::Scene::BehaviorTreeComponent&, Fox::Scene::BehaviorTreeComponent& value) { value.started = false; value.active.clear(); }));
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::FlockComponent>(graph,
					[](const Fox::Scene::FlockComponent&, const Fox::Scene::FlockComponent&) { return true; },
					[](const Fox::Scene::FlockComponent&, Fox::Scene::FlockComponent& value) { value.placed = false; }));
				snapshot->restores.push_back(SnapshotOf<Fox::Scene::SoundComponent>(graph,
					[](const Fox::Scene::SoundComponent&, const Fox::Scene::SoundComponent&) { return true; },
					[](const Fox::Scene::SoundComponent&, Fox::Scene::SoundComponent& value) { value.voice = 0; }));
				snapshot->restores.push_back(SnapshotOf<ScriptComponent>(graph,
					[](const ScriptComponent&, const ScriptComponent&) { return true; },
					[](const ScriptComponent&, ScriptComponent& value) {
						for (auto& entry : value.scripts) {
							entry.instance = 0;
						}
					}));
				snapshot->restores.push_back(SnapshotOf<NavAgentComponent>(graph,
					[](const NavAgentComponent&, const NavAgentComponent&) { return true; },
					[](const NavAgentComponent&, NavAgentComponent& value) { value.Invalidate(); }));
				snapshot->restores.push_back(SnapshotOf<LightComponent>(graph,
					[](const LightComponent&, const LightComponent&) { return true; },
					[](const LightComponent& now, LightComponent& value) {
						value.placed = now.placed;
						value.index = now.index;
						value.uploaded = now.uploaded;
						value.object = now.object;
						value.placedMatrix = now.placedMatrix;
						value.placedEmission = now.placedEmission;
						value.placedTwoSided = now.placedTwoSided;
					}));
				snapshot->restores.push_back(SnapshotOf<WaterComponent>(graph,
					[](const WaterComponent& now, const WaterComponent& saved) {
						return now.size == saved.size && now.cellSize == saved.cellSize && now.sprayDroplets == saved.sprayDroplets;
					},
					[](const WaterComponent& now, WaterComponent& value) {
						value.placed = now.placed;
						value.surface = now.surface;
						value.spraySurface = now.spraySurface;
						value.hasSpray = now.hasSpray;
						value.simulation = now.simulation;
						value.placedMatrix = now.placedMatrix;
					}));
				// Meshes: only whether they show (anything else about them needs a rebuild anyway)
				snapshot->restores.push_back(SnapshotOf<MeshComponent>(graph,
					[](const MeshComponent& now, const MeshComponent& saved) {
						return now.type == saved.type && now.file == saved.file && now.displacement == saved.displacement
							&& now.tree == saved.tree && now.radius == saved.radius && now.size == saved.size && now.height == saved.height
							&& now.tiled == saved.tiled && now.tileSize == saved.tileSize && now.detail == saved.detail;
					},
					[](const MeshComponent& now, MeshComponent& value) {
						const bool enabled = value.enabled, wireframe = value.wireframe;
						const glm::vec3 outlineColor = value.outlineColor;
						const float outlineStrength = value.outlineStrength, outlineWidth = value.outlineWidth;
						value = now;
						value.enabled = enabled;
						value.wireframe = wireframe;
						value.outlineColor = outlineColor;
						value.outlineStrength = outlineStrength;
						value.outlineWidth = outlineWidth;
					}));
				playScene = std::move(snapshot);
			}

			void MainRayTracingScene::RestorePlaySnapshot() {
				if (!playScene) {
					return;
				}
				PlaySnapshot& snapshot = *playScene;

				// The quick way when the same entities are there with the same kinds of components, and nothing
				// needed a rebuild meanwhile
				bool quick = rebuildCount == snapshot.rebuilds && !structureChanged && !treesChanged && graph.DepthFirst() == snapshot.order;
				for (const auto& restore : snapshot.restores) {
					quick = quick && restore(false);
				}

				const Environment& before = snapshot.environment;
				const bool groundChanged = before.ground != environment.ground || before.terrain != environment.terrain
					|| before.groundHeight != environment.groundHeight || before.groundMaterial.color != environment.groundMaterial.color
					|| before.groundMaterial.roughness != environment.groundMaterial.roughness;
				environment = before;
				if (snapshot.switched) {
					// The game was in another scene
					quick = false;
					ReplaceTerrain(std::move(snapshot.terrain));
					cameraManager.Clear();
					cameraManager.GetPaths() = std::move(snapshot.paths);
					cameraManager.SetActivePath(snapshot.activePath);
					cutscenes = std::move(snapshot.cutscenes);
					cutscenePlayer = CutscenePlayer{};
					scenePath = snapshot.scenePath;
					sunBefore = SunBefore{};
				}

				if (quick) {
					for (const auto& restore : snapshot.restores) {
						restore(true);
					}
					graph.UpdateTransforms();
					if (groundChanged) {
						structureChanged = true;
					}
					std::cout << "Play: stopped, the scene is back as it was\n";
					return;
				}

				// Otherwise the whole scene again, from the snapshot (one rebuild; its trees are the same trees)
				Fox::Scene::SceneGraph restored;
				try {
					TreeAssets assets;
					assets.loaded = snapshot.trees;
					treeAssets = &assets;
					EntitiesFromJson(json::parse(snapshot.entities), restored);
					treeAssets = nullptr;
					InstantiateAll(restored);
				}
				catch (const std::exception& e) {
					treeAssets = nullptr;
					std::cout << "Play: could not restore the scene (" << e.what() << "): it stays as it is\n";
					return;
				}
				// What was hidden in the editor still is (not in the JSON: it is not saved)
				const std::vector<Entity> restoredOrder = restored.DepthFirst();
				for (const auto& [index, name] : snapshot.hidden) {
					if (index < restoredOrder.size() && restored.GetName(restoredOrder[index]) == name) {
						restored.SetHiddenInEditor(restoredOrder[index], true);
					}
				}
				vkDeviceWaitIdle(device); // The last frame may still use what goes with the entities (water)
				graph = std::move(restored);
				objectEntities.clear();
				structureChanged = true;
				treesChanged = true;
				std::cout << "Play: stopped, the scene is back as it was (rebuilt: entities or meshes changed while it played)\n";
			}

			bool MainRayTracingScene::StartPlay(std::string& error) {
				if (physicsPlaying) {
					return true;
				}
				clock = GameClock{};
				TakePlaySnapshot();
				if (!StartPhysics(error)) {
					playScene.reset();
					return false;
				}
				// Sounds that play when the game starts
				std::vector<Entity> starting;
				graph.GetRegistry().Each<Fox::Scene::SoundComponent>([&](Entity entity, Fox::Scene::SoundComponent& sound) {
					sound.voice = 0;
					if (sound.enabled && sound.playOnStart && graph.IsActiveInHierarchy(entity)) {
						starting.push_back(entity);
					}
				});
				if (audio) {
					audio->StopAll(); // Previews
				}
				for (Entity entity : starting) {
					PlayEntitySound(entity);
				}
				std::cout << "Play: started\n";
				return true;
			}

			void MainRayTracingScene::StopPlay(bool restore) {
				if (!physicsPlaying) {
					playScene.reset();
					return;
				}
				StopScripts();  // OnStop, while everything is as the game left it
				if (audio) {
					audio->StopAll(); // The game's sounds end with it
				}
				graph.GetRegistry().Each<Fox::Scene::SoundComponent>([](Entity, Fox::Scene::SoundComponent& sound) { sound.voice = 0; });
				StopPhysics(); // Bodies out, entities back where they were
				if (restore) {
					RestorePlaySnapshot();
					if (playCullingGrid) {
						environment.cullingGrid = *playCullingGrid;
					}
				}
				playCullingGrid.reset();
				playScene.reset();
				clock = GameClock{};
				StopSceneSwitching();
			}

			bool MainRayTracingScene::LoadFromFile(const std::string& path, CameraPose& camera, std::string& error) {
				StopPlay(false);
				SceneContents contents;
				if (!ReadSceneFile(path, contents, error)) {
					return false;
				}
				camera = contents.camera;
				ReplaceContents(std::move(contents));
				scenePath = path;
				return true;
			}

			bool MainRayTracingScene::ReadSceneFile(const std::string& path, SceneContents& contents, std::string& error) {
				json file;
				try {
					std::ifstream in(std::filesystem::path(Fox::Core::Project::Resolve(path)));
					if (!in) {
						error = "Cannot read " + path;
						return false;
					}
					file = json::parse(in, nullptr, true, true); // Comments allowed
				}
				catch (const std::exception& e) {
					error = path + ": " + e.what();
					return false;
				}

				// One of a newer engine would lose what this one does not know when saved
				if (file.is_object() && file.value("version", 1) > FILE_VERSION) {
					error = path + " was saved by a newer Fox Engine than this one (" FOX_ENGINE_VERSION_STRING "): update the engine to open it";
					return false;
				}

				// Read everything first: a broken file leaves the current scene as it is
				Fox::Scene::SceneGraph& newGraph = contents.graph;
				Fox::Scene::Terrain& newTerrain = contents.terrain;
				try {
					if (file.contains("terrain")) {
						const json& entry = file.at("terrain");
						// Ground types added to Textures/terrain since the scene was saved become layers of it too,
						// painted nowhere until the brush puts them somewhere
						Fox::Scene::TerrainSettings terrainSettings = entry.get<Fox::Scene::TerrainSettings>();
						// Layers saved before terrain could glow: the emissive.png beside their albedo, if there is one
						if (entry.contains("layers") && entry["layers"].is_array()) {
							for (size_t i = 0; i < terrainSettings.layers.size() && i < entry["layers"].size(); i++) {
								Fox::Scene::TerrainLayer& layer = terrainSettings.layers[i];
								if (!entry["layers"][i].contains("emissive") && !layer.albedo.empty()) {
									const std::string glow = std::filesystem::path(layer.albedo).parent_path().generic_string() + "/emissive.png";
									if (Fox::Core::Project::Exists(glow)) {
										layer.emissive = glow;
									}
								}
							}
						}
						terrainSettings.AddMissingLayers();
						newTerrain.Create(terrainSettings);
						const std::string heightsFile = entry.value("heights", std::string());
						const std::string blendFile = entry.value("blend", std::string());
						if (!heightsFile.empty() && !newTerrain.LoadHeights(heightsFile, error)) {
							return false;
						}
						if (!blendFile.empty() && !newTerrain.LoadBlend(newTerrain.BlendFiles(blendFile), error)) {
							return false;
						}
						const std::string detailFile = entry.value("detail", std::string());
						if (!detailFile.empty() && !newTerrain.LoadDetail(detailFile, error)) {
							return false;
						}
						const std::string fineFile = entry.value("fine", std::string());
						if (!fineFile.empty() && !newTerrain.LoadFine(fineFile, error)) {
							return false;
						}
					}
					contents.paths = file.value("cameraPaths", std::vector<Fox::Scene::CameraPath>{});
					contents.activePath = file.value("activeCameraPath", 0);
					contents.cutscenes = file.value("cutscenes", std::vector<Fox::Scene::Cutscene>{});
					contents.camera = file.value("camera", CameraPose{});
					contents.environment = file.value("environment", Environment{});

					if (file.contains("entities")) {
						TreeAssets assets;
						for (const json& entry : file.value("treeAssets", json::array())) {
							assets.loaded.push_back(TreeFromJson(entry));
						}
						treeAssets = &assets;
						try {
							EntitiesFromJson(file.at("entities"), newGraph);
						}
						catch (...) {
							treeAssets = nullptr;
							throw;
						}
						treeAssets = nullptr;
						InstantiateAll(newGraph);
					}
					else {
						Version1FromJson(file, newGraph);
					}
					if (file.value("version", 1) < 3) {
						SunFromEnvironment(file.value("environment", json()), newGraph);
					}
				}
				catch (const std::exception& e) {
					error = path + ": " + e.what();
					return false;
				}

				return true;
			}

			void MainRayTracingScene::ReplaceTerrain(Fox::Scene::Terrain&& newTerrain) {
				ResetTerrain();
				if (newTerrain.IsCreated()) {
					newTerrain.blendTextures = terrain.blendTextures; // Reused when the size matches
					newTerrain.blendTextureResolution = terrain.blendTextureResolution;
					terrain = std::move(newTerrain);
					terrain.MarkAllDirty();
				}
			}

			void MainRayTracingScene::ReplaceContents(SceneContents&& contents) {
				vkDeviceWaitIdle(device); // The last frame may still use what goes with the entities (water)
				graph = std::move(contents.graph);
				objectEntities.clear();
				environment = contents.environment;
				sunBefore = SunBefore{}; // Of the scene before
				ReplaceTerrain(std::move(contents.terrain));
				cameraManager.Clear();
				cameraManager.GetPaths() = std::move(contents.paths);
				cutscenes = std::move(contents.cutscenes);
				cutscenePlayer = CutscenePlayer{};
				cameraManager.SetActivePath(contents.activePath);
				pendingCamera = contents.camera; // The renderer moves the camera there (TakePendingCamera)
				hasPendingCamera = true;
				structureChanged = true;
				treesChanged = true;
			}

			// --- Unsaved changes ---

			std::string MainRayTracingScene::ContentText() {
				const bool fromSnapshot = physicsPlaying && playScene;
				const bool away = fromSnapshot && playScene->switched; // The game is in another scene
				json content;
				content["environment"] = fromSnapshot ? playScene->environment : environment;
				if (json& time = content["environment"]["timeOfDay"]; time.is_object() && time.value("dayLength", 0.0f) > 0.0f) {
					time.erase("hour"); // Passes by itself
				}
				const Fox::Scene::Terrain& ground = away ? playScene->terrain : terrain;
				if (ground.IsCreated()) {
					content["terrain"] = ground.settings;
					content["terrainEdits"] = ground.edits;
				}
				content["cameraPaths"] = away ? playScene->paths : cameraManager.GetPaths();
				content["cutscenes"] = away ? playScene->cutscenes : cutscenes;
				if (fromSnapshot) {
					content["entities"] = json::parse(playScene->entities);
					content["treeAssets"] = json::parse(playScene->treeAssets);
				}
				else {
					RefreshPrefabOverrides();
					TreeAssets assets;
					treeAssets = &assets;
					content["entities"] = EntitiesToJson(graph);
					treeAssets = nullptr;
					content["treeAssets"] = std::move(assets.list);
				}
				return content.dump();
			}

			bool MainRayTracingScene::SameContent(const std::string& a, const std::string& b) {
				if (a == b) {
					return true;
				}
				// Rotations go through quaternions and back: the same one may come out as other Euler angles (180 or -180),
				// so they are compared as matrices, loosely (Same's tolerance is relative)
				std::function<void(json&)> coarse = [&](json& value) {
					for (json& child : value) {
						if (child.is_structured()) coarse(child);
					}
					if (!value.is_object() || !value.contains("rotation")) {
						return;
					}
					json& rotation = value["rotation"];
					if (rotation.is_array() && rotation.size() == 3 && rotation[0].is_number() && rotation[1].is_number() && rotation[2].is_number()) {
						const glm::mat3 matrix = glm::mat3_cast(glm::quat(glm::radians(glm::vec3(rotation[0].get<float>(), rotation[1].get<float>(), rotation[2].get<float>()))));
						rotation = json::array();
						for (int i = 0; i < 9; i++) {
							rotation.push_back(20.0 + matrix[i / 3][i % 3]);
						}
					}
				};
				json first = json::parse(a, nullptr, false), second = json::parse(b, nullptr, false);
				coarse(first);
				coarse(second);
				return Same(first, second);
			}

			// --- Prefabs ---

			std::shared_ptr<MainRayTracingScene::PrefabAsset> MainRayTracingScene::LoadPrefab(const std::string& file, std::string& error) {
				std::error_code failed;
				const auto written = std::filesystem::last_write_time(file, failed);
				if (failed) {
					error = "no prefab " + file;
					return nullptr;
				}
				auto found = prefabs.find(file);
				if (found != prefabs.end() && found->second->written == written) {
					return found->second;
				}
				try {
					std::ifstream in(std::filesystem::path(Fox::Core::Project::Resolve(file)));
					const json j = json::parse(in, nullptr, true, true);
					auto asset = std::make_shared<PrefabAsset>();
					asset->entities = j.value("entities", json::array()).dump();
					const json trees = j.value("treeAssets", json::array());
					asset->treeAssets = trees.dump();
					// Its trees once, for all its instances (instances of the same tree: one geometry)
					for (const json& tree : trees) {
						asset->trees.push_back(TreeFromJson(tree));
					}
					asset->written = written;
					prefabs[file] = asset;
					return asset;
				}
				catch (const std::exception& e) {
					error = file + ": " + e.what();
					return nullptr;
				}
			}

			bool MainRayTracingScene::SavePrefabFile(Entity root, const std::string& file, std::string& error) {
				TreeAssets assets;
				treeAssets = &assets;
				json entities = EntitiesToJson(graph, root);
				treeAssets = nullptr;
				// The root's own link is not part of the prefab
				if (!entities.empty() && entities[0].contains("components")) {
					entities[0]["components"].erase("prefab");
					entities[0]["parent"] = -1;
				}
				const json content = { { "version", 1 }, { "entities", entities }, { "treeAssets", assets.list } };
				try {
					std::filesystem::create_directories(std::filesystem::path(file).parent_path());
					std::ofstream out(file);
					if (!out) {
						error = "Cannot write " + file;
						return false;
					}
					json shortened = content;
					ShortenFloats(shortened);
					out << shortened.dump(2) << "\n";
				}
				catch (const std::exception& e) {
					error = file + ": " + e.what();
					return false;
				}
				// Cached with the trees the scene already has, so its instances share them
				auto asset = std::make_shared<PrefabAsset>();
				asset->entities = entities.dump();
				asset->treeAssets = assets.list.dump();
				asset->trees.resize(assets.list.size());
				for (Entity e : graph.Subtree(root)) {
					if (const MeshComponent* mesh = graph.GetRegistry().TryGet<MeshComponent>(e); mesh && mesh->tree) {
						auto id = assets.ids.find(mesh->tree.get());
						if (id != assets.ids.end()) {
							asset->trees[id->second] = mesh->tree;
						}
					}
				}
				std::error_code failed;
				asset->written = std::filesystem::last_write_time(file, failed);
				prefabs[file] = asset;
				return true;
			}

			bool MainRayTracingScene::InstantiateInto(Fox::Scene::SceneGraph& target, Entity root, int depth, std::string& error) {
				const Fox::Scene::PrefabComponent* link = target.GetRegistry().TryGet<Fox::Scene::PrefabComponent>(root);
				if (!link) {
					return false;
				}
				if (depth > 8) {
					error = "prefabs inside each other too deep (one contains itself?)";
					return false;
				}
				const auto asset = LoadPrefab(link->file, error);
				if (!asset) {
					return false;
				}
				json list = json::parse(asset->entities);
				if (list.empty()) {
					return true;
				}
				ApplyOverrides(list, link->overrides);

				TreeAssets assets;
				assets.loaded = asset->trees;
				treeAssets = &assets;
				std::vector<Entity> created(list.size());
				created[0] = root;
				try {
					for (size_t i = 0; i < list.size(); i++) {
						const json& entry = list[i];
						const json components = entry.value("components", json::object());
						Entity entity = root;
						if (i > 0) {
							const int parent = entry.value("parent", -1);
							const Entity under = parent >= 0 && parent < static_cast<int>(i) ? created[parent] : root;
							entity = target.CreateEntity(entry.value("name", std::string("Entity")), under);
							target.SetActive(entity, entry.value("active", true));
							target.GetRegistry().Remove<TransformComponent>(entity); // Only when listed
							created[i] = entity;
						}
						for (const ComponentSerializer& serializer : COMPONENT_SERIALIZERS) {
							const std::string key = serializer.key;
							// The instance keeps its own transform and link
							if (i == 0 && (key == "transform" || key == "prefab")) {
								continue;
							}
							if (components.contains(key)) {
								serializer.load(target, entity, components.at(key));
							}
						}
					}
				}
				catch (const std::exception& e) {
					treeAssets = nullptr;
					error = link->file + ": " + e.what();
					return false;
				}
				treeAssets = nullptr;
				target.UpdateTransforms();

				// Prefabs inside it fill themselves
				for (size_t i = 1; i < created.size(); i++) {
					if (target.GetRegistry().Has<Fox::Scene::PrefabComponent>(created[i])) {
						std::string inner;
						if (!InstantiateInto(target, created[i], depth + 1, inner)) {
							std::cout << "Prefab: " << inner << "\n";
						}
					}
				}
				return true;
			}

			void MainRayTracingScene::InstantiateAll(Fox::Scene::SceneGraph& target) {
				std::vector<Entity> roots;
				for (Entity entity : target.DepthFirst()) {
					if (!target.GetRegistry().Has<Fox::Scene::PrefabComponent>(entity)) {
						continue;
					}
					bool nested = false;
					for (Entity e = target.GetParent(entity); target.IsValid(e); e = target.GetParent(e)) {
						nested = nested || target.GetRegistry().Has<Fox::Scene::PrefabComponent>(e);
					}
					if (!nested) {
						roots.push_back(entity);
					}
				}
				for (Entity root : roots) {
					std::string error;
					if (!InstantiateInto(target, root, 0, error)) {
						std::cout << "Prefab: " << error << " (" << target.GetName(root) << " stays empty)\n";
					}
				}
			}

			MainRayTracingScene::Entity MainRayTracingScene::PrefabRootOf(Entity entity) const {
				for (Entity e = entity; graph.IsValid(e); e = graph.GetParent(e)) {
					if (graph.GetRegistry().Has<Fox::Scene::PrefabComponent>(e)) {
						return e;
					}
				}
				return Entity{};
			}

			std::map<std::string, std::string> MainRayTracingScene::GetPrefabOverrides(Entity root) {
				const auto* link = graph.GetRegistry().TryGet<Fox::Scene::PrefabComponent>(root);
				std::string error;
				const auto asset = link ? LoadPrefab(link->file, error) : nullptr;
				if (!asset) {
					return link ? link->overrides : std::map<std::string, std::string>{};
				}
				json expected = json::parse(asset->entities);
				InlineTrees(expected, json::parse(asset->treeAssets));
				treeAssets = nullptr; // Trees in place
				const json actual = EntitiesToJson(graph, root);
				return DiffEntities(expected, actual);
			}

			void MainRayTracingScene::RefreshPrefabOverrides() {
				std::vector<Entity> roots;
				graph.GetRegistry().Each<Fox::Scene::PrefabComponent>([&](Entity entity, Fox::Scene::PrefabComponent&) { roots.push_back(entity); });
				// Instances inside instances first: the outer ones compare their (fresh) overrides too
				auto depth = [&](Entity e) {
					int d = 0;
					for (Entity p = graph.GetParent(e); graph.IsValid(p); p = graph.GetParent(p)) d++;
					return d;
				};
				std::sort(roots.begin(), roots.end(), [&](Entity a, Entity b) { return depth(a) > depth(b); });
				for (Entity root : roots) {
					auto overrides = GetPrefabOverrides(root);
					graph.GetRegistry().Get<Fox::Scene::PrefabComponent>(root).overrides = std::move(overrides);
				}
			}

			namespace {
				std::string PrefabFileName(const std::string& name) {
					std::string clean;
					for (char c : name) {
						clean += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_') ? c : (c == ' ' ? '_' : '\0');
					}
					clean.erase(std::remove(clean.begin(), clean.end(), '\0'), clean.end());
					return clean.empty() ? "Prefab" : clean;
				}
			}

			bool MainRayTracingScene::CreatePrefab(Entity root, const std::string& name, std::string& file, std::string& error) {
				if (!graph.IsValid(root)) {
					error = "Nothing selected";
					return false;
				}
				const Entity owner = PrefabRootOf(graph.GetParent(root));
				if (graph.IsValid(owner)) {
					error = "It is part of the prefab instance " + graph.GetName(owner) + ": unpack that first";
					return false;
				}
				const std::string base = std::string(PREFAB_FOLDER) + "/" + PrefabFileName(name);
				file = base + ".prefab.json";
				for (int n = 2; std::filesystem::exists(file); n++) {
					file = base + "_" + std::to_string(n) + ".prefab.json";
				}
				// An instance saved as a new prefab: what it shows now
				graph.GetRegistry().Remove<Fox::Scene::PrefabComponent>(root);
				if (!SavePrefabFile(root, file, error)) {
					return false;
				}
				graph.GetRegistry().Add<Fox::Scene::PrefabComponent>(root, Fox::Scene::PrefabComponent{ file, {} });
				std::cout << "Prefab: saved " << file << "\n";
				return true;
			}

			MainRayTracingScene::Entity MainRayTracingScene::InstantiatePrefab(const std::string& file, const glm::vec3& position, Entity parent, std::string& error) {
				const auto asset = LoadPrefab(file, error);
				if (!asset) {
					return Entity{};
				}
				const json list = json::parse(asset->entities);
				const std::string name = !list.empty() ? list[0].value("name", std::string("Prefab")) : std::filesystem::path(file).stem().stem().string();
				const Entity root = graph.CreateEntity(name, parent);
				Fox::Scene::Transform transform;
				if (!list.empty() && list[0].contains("components") && list[0]["components"].contains("transform")) {
					transform = TransformFromJson(list[0]["components"]["transform"]);
				}
				transform.position = position;
				graph.SetWorldTransform(root, transform);
				graph.GetRegistry().Add<Fox::Scene::PrefabComponent>(root, Fox::Scene::PrefabComponent{ file, {} });
				if (!InstantiateInto(graph, root, 0, error)) {
					graph.DestroyEntity(root);
					return Entity{};
				}
				structureChanged = true;
				treesChanged = true;
				return root;
			}

			void MainRayTracingScene::RebuildPrefabInstance(Entity root, const std::map<std::string, std::string>& overrides) {
				auto* link = graph.GetRegistry().TryGet<Fox::Scene::PrefabComponent>(root);
				if (!link) {
					return;
				}
				link->overrides = overrides;
				// Empty it: what is under it, and its components (but its transform and link)
				const std::vector<Entity> children = graph.GetChildren(root);
				for (Entity child : children) {
					DestroyEntity(child);
				}
				auto& registry = graph.GetRegistry();
				if (registry.Has<MeshComponent>(root)) RemoveMeshComponent(root);
				if (registry.Has<LightComponent>(root)) RemoveLightComponent(root);
				if (auto* water = registry.TryGet<Fox::Scene::WaterComponent>(root)) {
					water->enabled = false;
					Update(0.0f);
					registry.Remove<Fox::Scene::WaterComponent>(root);
				}
				registry.Remove<Fox::Scene::PhysicsComponent>(root);
				registry.Remove<Fox::Scene::NavAgentComponent>(root);
				registry.Remove<Fox::Scene::VolumeComponent>(root);
				registry.Remove<Fox::Scene::CameraComponent>(root);
				registry.Remove<Fox::Scene::ScriptComponent>(root);

				std::string error;
				if (!InstantiateInto(graph, root, 0, error)) {
					std::cout << "Prefab: " << error << "\n";
				}
				structureChanged = true;
				treesChanged = true;
			}

			bool MainRayTracingScene::ApplyPrefab(Entity root, std::string& error) {
				const auto* link = graph.GetRegistry().TryGet<Fox::Scene::PrefabComponent>(root);
				if (!link) {
					error = "Not a prefab instance";
					return false;
				}
				const std::string file = link->file;
				// The other instances keep what they changed from the prefab as it was
				std::vector<std::pair<Entity, std::map<std::string, std::string>>> others;
				graph.GetRegistry().Each<Fox::Scene::PrefabComponent>([&](Entity entity, Fox::Scene::PrefabComponent& other) {
					if (entity != root && other.file == file) {
						others.emplace_back(entity, std::map<std::string, std::string>{});
					}
				});
				for (auto& [entity, overrides] : others) {
					overrides = GetPrefabOverrides(entity);
				}

				graph.GetRegistry().Remove<Fox::Scene::PrefabComponent>(root);
				const bool saved = SavePrefabFile(root, file, error);
				graph.GetRegistry().Add<Fox::Scene::PrefabComponent>(root, Fox::Scene::PrefabComponent{ file, {} });
				if (!saved) {
					return false;
				}
				for (const auto& [entity, overrides] : others) {
					RebuildPrefabInstance(entity, overrides);
				}
				std::cout << "Prefab: applied to " << file << ", " << others.size() << " other instance" << (others.size() == 1 ? "" : "s") << " updated\n";
				return true;
			}

			bool MainRayTracingScene::RevertPrefab(Entity root, const std::string& key, std::string& error) {
				if (!graph.GetRegistry().Has<Fox::Scene::PrefabComponent>(root)) {
					error = "Not a prefab instance";
					return false;
				}
				auto overrides = GetPrefabOverrides(root);
				if (key.empty()) {
					overrides.clear();
				}
				else {
					overrides.erase(key);
				}
				RebuildPrefabInstance(root, overrides);
				return true;
			}

			void MainRayTracingScene::UnpackPrefab(Entity root) {
				graph.GetRegistry().Remove<Fox::Scene::PrefabComponent>(root);
			}

			std::vector<std::string> MainRayTracingScene::ListPrefabs() const {
				std::vector<std::string> files;
				for (const std::string& file : Fox::Core::Project::ListFiles(PREFAB_FOLDER, false)) { // The project's and the engine's
					if (file.size() > 12 && file.substr(file.size() - 12) == ".prefab.json") {
						files.push_back(file);
					}
				}
				std::sort(files.begin(), files.end());
				return files;
			}

			size_t MainRayTracingScene::CountPrefabInstances(const std::string& file) const {
				size_t count = 0;
				graph.GetRegistry().Each<Fox::Scene::PrefabComponent>([&](Entity, const Fox::Scene::PrefabComponent& link) {
					count += link.file == file ? 1 : 0;
				});
				return count;
			}

			// --- As JSON (the MCP server's tools): parts of the scene as its file writes them ---

			namespace {
				const ComponentSerializer* FindSerializer(const std::string& key) {
					for (const ComponentSerializer& serializer : COMPONENT_SERIALIZERS) {
						if (key == serializer.key) {
							return &serializer;
						}
					}
					return nullptr;
				}

				// Takes the component of that key off the entity; false if the key is not a component's
				bool RemoveByKey(SceneGraph& graph, Entity entity, const std::string& key) {
					auto& r = graph.GetRegistry();
					using namespace Fox::Scene;
					if (key == "transform") r.Remove<TransformComponent>(entity);
					else if (key == "mesh") r.Remove<MeshComponent>(entity);
					else if (key == "light") r.Remove<LightComponent>(entity);
					else if (key == "water") r.Remove<WaterComponent>(entity);
					else if (key == "physics") r.Remove<PhysicsComponent>(entity);
					else if (key == "prefab") r.Remove<PrefabComponent>(entity);
					else if (key == "script") r.Remove<ScriptComponent>(entity);
					else if (key == "text") r.Remove<TextComponent>(entity);
					else if (key == "uiCanvas") r.Remove<UICanvasComponent>(entity);
					else if (key == "uiButton") r.Remove<UIButtonComponent>(entity);
					else if (key == "uiDraggable") r.Remove<UIDraggableComponent>(entity);
					else if (key == "uiStateMachine") r.Remove<UIStateMachineComponent>(entity);
					else if (key == "uiAnimation") r.Remove<UIAnimationComponent>(entity);
					else if (key == "sprite") r.Remove<SpriteComponent>(entity);
					else if (key == "particles") r.Remove<ParticleComponent>(entity);
					else if (key == "cloth") r.Remove<ClothComponent>(entity);
					else if (key == "clutter") r.Remove<ClutterComponent>(entity);
					else if (key == "pathFollower") r.Remove<PathFollowerComponent>(entity);
					else if (key == "terrainPath") r.Remove<TerrainPathComponent>(entity);
					else if (key == "flock") r.Remove<FlockComponent>(entity);
					else if (key == "behaviorTree") r.Remove<BehaviorTreeComponent>(entity);
					else if (key == "sound") r.Remove<SoundComponent>(entity);
					else if (key == "decal") r.Remove<DecalComponent>(entity);
					else if (key == "material") r.Remove<MaterialComponent>(entity);
					else if (key == "animator") r.Remove<AnimatorComponent>(entity);
					else if (key == "ik") r.Remove<IKComponent>(entity);
					else if (key == "morph") r.Remove<MorphComponent>(entity);
					else if (key == "face") r.Remove<FaceComponent>(entity);
					else if (key == "foliage") r.Remove<FoliageComponent>(entity);
					else if (key == "destructible") r.Remove<DestructibleComponent>(entity);
					else if (key == "camera") r.Remove<CameraComponent>(entity);
					else if (key == "volume") r.Remove<VolumeComponent>(entity);
					else if (key == "navAgent") r.Remove<NavAgentComponent>(entity);
					else return false;
					return true;
				}

				std::string KeyList() {
					std::string keys;
					for (const ComponentSerializer& serializer : COMPONENT_SERIALIZERS) {
						keys += (keys.empty() ? "" : ", ") + std::string(serializer.key);
					}
					return keys;
				}
			}

			std::vector<std::string> MainRayTracingScene::GetComponentKeys() {
				std::vector<std::string> keys;
				for (const ComponentSerializer& serializer : COMPONENT_SERIALIZERS) {
					keys.push_back(serializer.key);
				}
				return keys;
			}

			std::string MainRayTracingScene::GetComponentsJson(Entity entity) {
				json components = json::object();
				if (!graph.IsValid(entity)) {
					return components.dump();
				}
				for (const ComponentSerializer& serializer : COMPONENT_SERIALIZERS) {
					json component;
					if (serializer.save(graph, entity, component)) {
						components[serializer.key] = std::move(component);
					}
				}
				ShortenFloats(components);
				return components.dump();
			}

			bool MainRayTracingScene::SetComponentJson(Entity entity, const std::string& key, const std::string& value, std::string& error) {
				const ComponentSerializer* serializer = FindSerializer(key);
				if (!serializer) {
					error = "No component \"" + key + "\". Components: " + KeyList();
					return false;
				}
				if (!graph.IsValid(entity)) {
					error = "No such entity";
					return false;
				}
				try {
					const json j = json::parse(value);
					if (!j.is_object()) {
						error = "A component is a JSON object";
						return false;
					}
					const MeshComponent* before = graph.GetRegistry().TryGet<MeshComponent>(entity);
					const bool wasTree = before && before->type == MeshComponent::Type::Tree;
					serializer->load(graph, entity, j);
					if (key == "transform") {
						return true; // Followed every frame
					}
					if (key == "mesh") {
						const MeshComponent* mesh = graph.GetRegistry().TryGet<MeshComponent>(entity);
						if (wasTree || (mesh && mesh->type == MeshComponent::Type::Tree)) {
							MarkTreesChanged();
						}
					}
					if (key == "prefab") {
						std::string problem;
						if (!InstantiateInto(graph, entity, 0, problem) && !problem.empty()) {
							error = "Prefab: " + problem;
						}
					}
					MarkStructureChanged();
					return true;
				}
				catch (const std::exception& e) {
					error = key + ": " + e.what();
					return false;
				}
			}

			bool MainRayTracingScene::RemoveComponentJson(Entity entity, const std::string& key, std::string& error) {
				if (!graph.IsValid(entity)) {
					error = "No such entity";
					return false;
				}
				if (key == "mesh") {
					const MeshComponent* mesh = graph.GetRegistry().TryGet<MeshComponent>(entity);
					if (mesh && mesh->type == MeshComponent::Type::Tree) {
						MarkTreesChanged();
					}
					RemoveMeshComponent(entity);
				}
				else if (key == "light") {
					RemoveLightComponent(entity);
				}
				else if (!RemoveByKey(graph, entity, key)) {
					error = "No component \"" + key + "\". Components: " + KeyList();
					return false;
				}
				MarkStructureChanged();
				return true;
			}

			std::string MainRayTracingScene::GetDefaultComponentJson(const std::string& key, std::string& error) {
				const ComponentSerializer* serializer = FindSerializer(key);
				if (!serializer) {
					error = "No component \"" + key + "\". Components: " + KeyList();
					return {};
				}
				try {
					SceneGraph scratch;
					const Entity entity = scratch.CreateEntity("Default");
					serializer->load(scratch, entity, json::object());
					json component;
					if (!serializer->save(scratch, entity, component)) {
						error = key + ": nothing to show";
						return {};
					}
					ShortenFloats(component);
					return component.dump();
				}
				catch (const std::exception& e) {
					error = key + ": " + e.what();
					return {};
				}
			}

			std::string MainRayTracingScene::GetSectionJson(const std::string& section, std::string& error) {
				json j;
				if (section == "environment") j = environment;
				else if (section == "cameraPaths") j = cameraManager.GetPaths();
				else if (section == "cutscenes") j = cutscenes;
				else {
					error = "No section \"" + section + "\" (environment, cameraPaths, cutscenes)";
					return {};
				}
				ShortenFloats(j);
				return j.dump();
			}

			bool MainRayTracingScene::SetSectionJson(const std::string& section, const std::string& value, std::string& error) {
				try {
					const json j = json::parse(value);
					if (section == "environment") {
						environment = j.get<Environment>();
						MarkStructureChanged();
					}
					else if (section == "cameraPaths") {
						const int active = cameraManager.GetActivePath();
						cameraManager.Clear();
						cameraManager.GetPaths() = j.get<std::vector<Fox::Scene::CameraPath>>();
						cameraManager.SetActivePath(active);
					}
					else if (section == "cutscenes") {
						const std::string playing = GetPlayingCutscene();
						cutscenes = j.get<std::vector<Fox::Scene::Cutscene>>();
						if (!playing.empty() && FindCutscene(playing) < 0) {
							StopCutscene();
						}
					}
					else {
						error = "No section \"" + section + "\" (environment, cameraPaths, cutscenes)";
						return false;
					}
					return true;
				}
				catch (const std::exception& e) {
					error = section + ": " + e.what();
					return false;
				}
			}
		}
	}
}
