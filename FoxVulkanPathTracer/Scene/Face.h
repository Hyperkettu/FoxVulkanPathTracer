#pragma once

#include <string>
#include <vector>

namespace Fox {

	namespace Scene {

		// Faces (FaceComponent): the defaults for a model's morph targets and lines of text as mouth shapes
		namespace Faces {

			// The model's targets that play a part (by name, any case, '_' '.' and '-' ignored): this engine's fox
			// (JawOpen, MouthWide, MouthRound, Smile, Frown, BrowsUp, BrowsAngry, BlinkL, BlinkR) or ARKit's (jawOpen,
			// mouthStretchLeft, mouthPucker, mouthSmileLeft, mouthFrownLeft, browInnerUp, browDownLeft, eyeBlinkLeft ...).
			// Parts: "jaw", "wide", "round", "smile", "frown", "browsUp", "browsAngry", "blink".
			std::vector<std::string> TargetsFor(const std::string& part, const std::vector<std::string>& targets);

			// Expressions (Neutral, Happy, Sad, Angry, Surprised, Scared, Sleepy, Suspicious, Laughing), visemes
			// (A, E, O, U, M, F, L) and the blink targets, for the model's targets. Keeps what the face has unless
			// replace; false when the model has none of them.
			bool MakeDefaults(FaceComponent& face, const std::vector<std::string>& targets, bool replace = false);

			// A line of text as mouth shapes: a key per letter (vowels longer, closed lips for m b p, pauses at spaces
			// and punctuation), speechRate letters a second, or stretched over duration seconds (> 0). length: when it
			// is said (the mouth at rest from then on).
			std::vector<FaceComponent::SpeechKey> Speech(const FaceComponent& face, const std::string& text, float duration, float& length);

			// The index of the expression (viseme) of that name (any case), -1 if none
			int FindPose(const std::vector<FaceComponent::Pose>& poses, const std::string& name);
		}
	}
}
