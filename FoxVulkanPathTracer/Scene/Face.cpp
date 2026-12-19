#include "FoxRenderer.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace Fox {

	namespace Scene {

		namespace Faces {

			namespace {
				std::string Key(const std::string& name) {
					std::string key;
					for (char c : name) {
						if (c == '_' || c == '.' || c == '-' || c == ' ') continue;
						key += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
					}
					return key;
				}

				// Each part's names, its own first (any found are used: a left and a right one both move)
				const std::vector<std::string>& NamesOf(const std::string& part) {
					static const std::vector<std::string> none;
					static const std::vector<std::pair<std::string, std::vector<std::string>>> parts = {
						{ "jaw", { "jawopen", "mouthopen", "visemeaa", "jaw" } },
						{ "wide", { "mouthwide", "mouthstretchleft", "mouthstretchright", "mouthstretch", "visemeih" } },
						{ "round", { "mouthround", "mouthpucker", "mouthfunnel", "visemeou" } },
						{ "smile", { "smile", "mouthsmile", "mouthsmileleft", "mouthsmileright" } },
						{ "frown", { "frown", "mouthfrown", "mouthfrownleft", "mouthfrownright" } },
						{ "browsUp", { "browsup", "browup", "browinnerup", "browouterupleft", "browouterupright" } },
						{ "browsAngry", { "browsangry", "browsdown", "browdown", "browdownleft", "browdownright" } },
						{ "blink", { "blinkl", "blinkr", "blinkleft", "blinkright", "eyeblinkleft", "eyeblinkright", "blink", "eyesclosed" } },
						// The eyes to its own left: ARKit's left eye looks out, its right eye in
						{ "eyesLeft", { "eyesleft", "lookleft", "eyelookoutleft", "eyelookinright" } },
						{ "eyesRight", { "eyesright", "lookright", "eyelookoutright", "eyelookinleft" } },
						{ "eyesUp", { "eyesup", "lookup", "eyelookupleft", "eyelookupright" } },
						{ "eyesDown", { "eyesdown", "lookdown", "eyelookdownleft", "eyelookdownright" } },
					};
					for (const auto& [name, names] : parts) {
						if (name == part) return names;
					}
					return none;
				}

				void Add(FaceComponent::Pose& pose, const std::vector<std::string>& targets, const std::string& part, float weight) {
					for (const std::string& target : TargetsFor(part, targets)) {
						pose.weights.push_back({ target, weight });
					}
				}

				uint32_t Hash(uint32_t x) {
					x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16;
					return x;
				}
			}

			std::vector<std::string> TargetsFor(const std::string& part, const std::vector<std::string>& targets) {
				std::vector<std::string> found;
				const auto& names = NamesOf(part);
				// The first name any target has, then its other side (left / right) as well
				for (const std::string& name : names) {
					for (const std::string& target : targets) {
						if (Key(target) == name && std::find(found.begin(), found.end(), target) == found.end()) found.push_back(target);
					}
					if (!found.empty()) {
						const bool sided = name.size() > 4 && (name.ends_with("left") || name.ends_with("right") || name.back() == 'l' || name.back() == 'r');
						if (!sided) break;
					}
				}
				return found;
			}

			int FindPose(const std::vector<FaceComponent::Pose>& poses, const std::string& name) {
				const std::string key = Key(name);
				for (size_t i = 0; i < poses.size(); i++) {
					if (Key(poses[i].name) == key) return static_cast<int>(i);
				}
				return -1;
			}

			bool MakeDefaults(FaceComponent& face, const std::vector<std::string>& targets, bool replace) {
				auto has = [&](const char* part) { return !TargetsFor(part, targets).empty(); };
				if (!has("jaw") && !has("smile") && !has("blink") && !has("browsUp") && !has("eyesLeft")) {
					return false;
				}
				if (replace || face.expressions.empty()) {
					face.expressions.clear();
					auto pose = [&](const char* name, std::initializer_list<std::pair<const char*, float>> parts) {
						FaceComponent::Pose p;
						p.name = name;
						for (const auto& [part, weight] : parts) Add(p, targets, part, weight);
						face.expressions.push_back(std::move(p));
					};
					pose("Neutral", {});
					pose("Happy", { { "smile", 1.0f }, { "browsUp", 0.3f } });
					pose("Laughing", { { "smile", 1.0f }, { "jaw", 0.45f }, { "browsUp", 0.4f }, { "blink", 0.35f } });
					pose("Sad", { { "frown", 0.9f }, { "browsUp", 0.7f }, { "blink", 0.2f } });
					pose("Angry", { { "browsAngry", 1.0f }, { "frown", 0.5f }, { "wide", 0.3f } });
					pose("Surprised", { { "browsUp", 1.0f }, { "jaw", 0.35f }, { "round", 0.4f } });
					pose("Scared", { { "browsUp", 1.0f }, { "wide", 0.7f }, { "jaw", 0.15f } });
					pose("Sleepy", { { "blink", 0.6f }, { "jaw", 0.05f } });
					pose("Suspicious", { { "browsAngry", 0.6f }, { "blink", 0.35f }, { "frown", 0.2f } });
				}
				if (replace || face.visemes.empty()) {
					face.visemes.clear();
					auto viseme = [&](const char* name, std::initializer_list<std::pair<const char*, float>> parts) {
						FaceComponent::Pose p;
						p.name = name;
						for (const auto& [part, weight] : parts) Add(p, targets, part, weight);
						face.visemes.push_back(std::move(p));
					};
					viseme("A", { { "jaw", 0.75f } });
					viseme("E", { { "jaw", 0.28f }, { "wide", 0.85f } });
					viseme("O", { { "jaw", 0.5f }, { "round", 0.75f } });
					viseme("U", { { "jaw", 0.18f }, { "round", 1.0f } });
					viseme("M", { { "round", 0.1f } });
					viseme("F", { { "jaw", 0.1f }, { "wide", 0.35f } });
					viseme("L", { { "jaw", 0.32f }, { "wide", 0.2f } });
				}
				if (replace || face.blinkTargets.empty()) {
					face.blinkTargets = TargetsFor("blink", targets);
				}
				if (replace || (face.eyeLeft.empty() && face.eyeRight.empty() && face.eyeUp.empty() && face.eyeDown.empty())) {
					face.eyeLeft = TargetsFor("eyesLeft", targets);
					face.eyeRight = TargetsFor("eyesRight", targets);
					face.eyeUp = TargetsFor("eyesUp", targets);
					face.eyeDown = TargetsFor("eyesDown", targets);
					// ARKit's eye targets turn about 30 degrees sideways, 25 up and down
					const bool arkit = !face.eyeLeft.empty() && Key(face.eyeLeft.front()).starts_with("eyelook");
					face.eyeYawRange = arkit ? 30.0f : 22.0f;
					face.eyeUpRange = arkit ? 25.0f : 13.0f;
					face.eyeDownRange = arkit ? 25.0f : 15.0f;
					face.state.eyesFound = false;
				}
				face.defaultsMade = true;
				return true;
			}

			std::vector<FaceComponent::SpeechKey> Speech(const FaceComponent& face, const std::string& text, float duration, float& length) {
				std::vector<FaceComponent::SpeechKey> keys;
				const float letter = 1.0f / std::max(face.speechRate, 1.0f);
				float time = 0.0f;
				auto viseme = [&](const char* name) { return FindPose(face.visemes, name); };
				const int A = viseme("A"), E = viseme("E"), O = viseme("O"), U = viseme("U"), M = viseme("M"), F = viseme("F"), L = viseme("L");
				auto add = [&](int v, float seconds, float strength) {
					// The same shape again (a doubled letter): held longer
					if (!keys.empty() && keys.back().viseme == v && v != M) {
						time += seconds;
						return;
					}
					keys.push_back({ time, v, strength });
					time += seconds;
				};
				auto pause = [&](float seconds) {
					if (keys.empty()) return; // Nothing said yet: no pause at the start
					add(-1, seconds, 1.0f);
				};
				for (size_t i = 0; i < text.size(); i++) {
					const unsigned char c = static_cast<unsigned char>(text[i]);
					// Vowels: a little stronger or weaker each, as syllables are
					const float stress = 0.85f + 0.3f * static_cast<float>(Hash(static_cast<uint32_t>(i) * 977u + c) & 1023u) / 1023.0f;
					if (c >= 0x80) {
						// UTF-8: the Latin vowels with marks (a o u e), the rest skipped
						if (c == 0xC3 && i + 1 < text.size()) {
							const unsigned char d = static_cast<unsigned char>(text[++i]) | 0x20;
							if (d == 0xa4 || d == 0xa5 || (d >= 0xa0 && d <= 0xa3)) add(d == 0xa5 ? O : A, letter * 1.3f, stress);
							else if (d == 0xb6 || d == 0xb8 || (d >= 0xb2 && d <= 0xb5)) add(O, letter * 1.3f, stress);
							else if (d >= 0xb9 && d <= 0xbc) add(U, letter * 1.3f, stress);
							else if (d >= 0xa8 && d <= 0xaf) add(E, letter * 1.3f, stress);
						}
						continue;
					}
					const char l = static_cast<char>(std::tolower(c));
					const char next = i + 1 < text.size() ? static_cast<char>(std::tolower(static_cast<unsigned char>(text[i + 1]))) : 0;
					switch (l) {
					case 'a': add(A, letter * 1.3f, stress); break;
					case 'e': case 'i': case 'y': add(E, letter * 1.2f, stress); break;
					case 'o': add(next == 'o' || next == 'u' ? U : O, letter * 1.3f, stress); break;
					case 'u': case 'w': case 'q': add(U, letter * 1.15f, stress); break;
					case 'm': case 'b': case 'p': add(M, letter * 0.9f, 1.0f); break;
					case 'f': case 'v': add(F, letter * 0.85f, 1.0f); break;
					case 's': case 'c': case 'j':
						add(next == 'h' ? U : L, letter * 0.8f, next == 'h' ? 0.6f : 0.7f);
						break;
					case 'h': if (keys.empty() || keys.back().viseme == -1) add(A, letter * 0.6f, 0.5f); break;
					case ' ': case '\t': pause(letter * 0.5f); break;
					case ',': case ';': case ':': case '-': pause(0.22f); break;
					case '.': case '!': case '?': case '\n': pause(0.45f); break;
					default:
						if (std::isalnum(c)) add(L, letter * 0.75f, 0.75f);
						break;
					}
				}
				if (keys.empty()) {
					length = 0.0f;
					return keys;
				}
				// Ends with the mouth at rest
				while (!keys.empty() && keys.back().viseme == -1) {
					time = keys.back().time;
					keys.pop_back();
				}
				keys.push_back({ time, -1, 1.0f });
				length = time;
				if (duration > 0.0f && length > 0.0f) {
					const float scale = duration / length;
					for (auto& key : keys) key.time *= scale;
					length = duration;
				}
				return keys;
			}
		}
	}
}
