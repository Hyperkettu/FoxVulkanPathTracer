#include "FoxRenderer.h"

#include "FoxVulkanPathTracer/Editor/Speech.h"
#include "FoxVulkanPathTracer/Editor/PluginTools.h"

#include <random>

namespace Fox {

	namespace Editor {

		namespace fs = std::filesystem;
		using namespace PluginTools;

		namespace {
			// Qwen3-TTS 1.7B VoiceDesign as qwentts.cpp reads it, 8 bits a weight: what speaks, and what turns that into sound
#define FOX_SPEECH_GGUF "https://huggingface.co/Serveurperso/Qwen3-TTS-GGUF/resolve/b7ee2e8c7459c3bea99da23e3d178125a7d1713c/"
			const std::vector<Download> DOWNLOADS = {
				{ FOX_SPEECH_GGUF "qwen-talker-1.7b-voicedesign-Q8_0.gguf", "models/qwen-talker-1.7b-voicedesign-Q8_0.gguf", 2042833824,
					"575610ab1ddcca4dca6bd9a64bcd859d93bbad8764f9cab24e1dbc0c51f62276", nullptr },
				{ FOX_SPEECH_GGUF "qwen-tokenizer-12hz-Q8_0.gguf", "models/qwen-tokenizer-12hz-Q8_0.gguf", 291150624,
					"1883beeed99348fc35e23dd225e9082f93f6f8c109330a33d935baa8acdbfd94", nullptr },
			};
#undef FOX_SPEECH_GGUF

			constexpr float LONGEST_SECONDS = 160.0f; // What the model says at once
			constexpr size_t MOST_TAKES = 30;         // Kept

			fs::path PluginFolder() {
				return Plugins::Folder(Plugins::SPEECH);
			}

			fs::path ProgramFile() {
				return BesideEditor("FoxSpeech.exe");
			}

			// About how long a text takes to say: 14 letters a second, or 4 of the Chinese, Japanese and Korean signs
			float SpokenSeconds(const std::string& text) {
				float seconds = 0.5f;
				for (unsigned char c : text) {
					if (c < 0x80) seconds += 1.0f / 14.0f;
					else if (c >= 0xE0) seconds += 1.0f / 4.0f;
					else if (c >= 0xC0) seconds += 1.0f / 14.0f;
				}
				return seconds;
			}

			bool WriteFile(const fs::path& file, const std::string& text) {
				std::ofstream out(file, std::ios::binary);
				out << text;
				out.flush();
				return static_cast<bool>(out);
			}

			// --- What a voice can be like: the choice, and how the description says it ---

			struct Choice {
				const char* name;
				const char* words;
			};
			const Choice GENDERS[] = { { "Any", "" }, { "Male", "male" }, { "Female", "female" }, { "Neither", "androgynous" } };
			const Choice AGES[] = { { "Any", "" }, { "Child", "young child, about 7 years old" }, { "Teenager", "teenager" },
				{ "Young adult", "young adult in their twenties" }, { "Middle-aged", "middle-aged adult" }, { "Old", "elderly person, over 70 years old" } };
			const Choice PITCHES[] = { { "Any", "" }, { "Very low", "a very low, deep pitch" }, { "Low", "a low pitch" }, { "Medium", "a medium pitch" },
				{ "High", "a high pitch" }, { "Very high", "a very high, squeaky pitch" } };
			const Choice TIMBRES[] = { { "Any", "" }, { "Clear", "clear and bright" }, { "Warm", "warm and rich" }, { "Smooth", "smooth and velvety" },
				{ "Raspy", "raspy and hoarse" }, { "Gravelly", "rough, gravelly and growling" }, { "Breathy", "soft and breathy" },
				{ "Nasal", "thin and nasal" }, { "Booming", "booming and resonant" } };
			const Choice EMOTIONS[] = { { "Neutral", "" }, { "Happy", "happy and cheerful" }, { "Excited", "excited and enthusiastic" },
				{ "Calm", "calm and soothing" }, { "Friendly", "friendly and kind" }, { "Sad", "sad and sorrowful, close to tears" },
				{ "Angry", "angry and furious" }, { "Afraid", "frightened, with a trembling voice" }, { "Surprised", "surprised and astonished" },
				{ "Mysterious", "mysterious and secretive" }, { "Menacing", "menacing and threatening" }, { "Proud", "proud and commanding" },
				{ "Sarcastic", "sarcastic and mocking" }, { "Tired", "tired and weary" }, { "Playful", "playful and mischievous" } };
			const Choice STRENGTHS[] = { { "Slight", "slightly " }, { "Normal", "" }, { "Strong", "extremely " } };
			const Choice PACES[] = { { "Any", "" }, { "Very slow", "very slowly, with long pauses" }, { "Slow", "slowly" }, { "Normal", "at a normal pace" },
				{ "Fast", "fast" }, { "Very fast", "very fast, hurriedly" } };
			const Choice LOUDNESSES[] = { { "Any", "" }, { "Whisper", "in a whisper" }, { "Quiet", "quietly" }, { "Normal", "at a normal volume" },
				{ "Loud", "loudly" }, { "Shout", "shouting" } };

			template <size_t N>
			void ChoiceCombo(const char* label, int& value, const Choice (&choices)[N], float width) {
				ImGui::SetNextItemWidth(width);
				if (ImGui::BeginCombo(label, choices[value].name)) {
					for (int i = 0; i < static_cast<int>(N); i++) {
						if (ImGui::Selectable(choices[i].name, i == value)) value = i;
						if (i == value) ImGui::SetItemDefaultFocus();
					}
					ImGui::EndCombo();
				}
			}

			// Voices to start from
			struct Preset {
				const char* name;
				int gender, age, pitch, timbre;
				const char* accent;
				const char* details;
				int emotion, strength, pace, loudness;
				const char* toneDetails;
			};
			const Preset PRESETS[] = {
				{ "Storyteller", 1, 4, 2, 2, "British English", "an experienced narrator of audiobooks", 3, 1, 2, 3, "with expressive, storytelling intonation" },
				{ "Young hero", 1, 3, 3, 1, "", "brave and energetic", 11, 1, 3, 3, "" },
				{ "Young heroine", 2, 3, 4, 1, "", "brave and energetic", 11, 1, 3, 3, "" },
				{ "Child", 0, 1, 5, 1, "", "innocent and curious", 1, 1, 4, 3, "" },
				{ "Old sage", 1, 5, 2, 4, "", "a wise wizard who has seen everything", 9, 1, 2, 2, "" },
				{ "Old seer", 2, 5, 3, 4, "", "a mystical fortune teller", 9, 2, 2, 2, "drawing out the important words" },
				{ "Orc", 1, 4, 1, 5, "", "a huge, brutish orc warrior", 6, 2, 3, 4, "growling between the words" },
				{ "Dark elf", 2, 3, 2, 3, "", "an elegant, cold and arrogant sorceress", 10, 1, 2, 2, "" },
				{ "Ancient god", 1, 4, 1, 8, "", "an ancient god whose voice echoes through a temple", 11, 2, 1, 4, "solemn and grand" },
				{ "Goblin", 1, 0, 5, 7, "", "a small, greedy and cunning goblin", 14, 2, 4, 3, "with a cackling edge" },
			};

			void Copy(char* to, size_t size, const std::string& from) {
				std::snprintf(to, size, "%s", from.c_str());
			}
		}

		// --- The generator ---

		const std::vector<const char*>& SpeechGenerator::Languages() {
			static const std::vector<const char*> languages = { "English", "Chinese", "Japanese", "Korean", "German", "French", "Russian", "Portuguese",
				"Spanish", "Italian" };
			return languages;
		}

		SpeechGenerator::~SpeechGenerator() {
			cancelled = true;
			if (worker.joinable()) worker.join();
			std::error_code error;
			if (!takesFolder.empty()) fs::remove_all(takesFolder, error);
		}

		const char* SpeechGenerator::ProgramProblem() {
			static bool there = false; // Looked for until it is there
			if (!there) {
				std::error_code error;
				there = fs::is_regular_file(ProgramFile(), error);
			}
			return there ? nullptr : "FoxSpeech.exe is not beside the editor's executable: build the FoxSpeech project of the engine's solution.";
		}

		void SpeechGenerator::CheckFiles(bool now) {
			const auto time = std::chrono::steady_clock::now();
			if (!now && checked && time - checkedAt < std::chrono::seconds(5)) return;
			checked = true;
			checkedAt = time;
			missing = BytesMissing(PluginFolder(), DOWNLOADS);
		}

		bool SpeechGenerator::IsInstalled() {
			CheckFiles(false);
			return missing == 0;
		}

		uint64_t SpeechGenerator::BytesToDownload() {
			CheckFiles(false);
			return missing;
		}

		SpeechGenerator::Status SpeechGenerator::GetStatus() {
			std::lock_guard<std::mutex> lock(mutex);
			Status result = status;
			if (busy) result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
			else result.task = Status::Task::None;
			return result;
		}

		std::vector<SpeechGenerator::Take> SpeechGenerator::GetTakes() {
			std::lock_guard<std::mutex> lock(mutex);
			return std::vector<Take>(takes.rbegin(), takes.rend());
		}

		void SpeechGenerator::SetStage(const std::string& stage, float progress) {
			std::lock_guard<std::mutex> lock(mutex);
			status.stage = stage;
			status.progress = progress;
		}

		void SpeechGenerator::Cancel() {
			cancelled = true;
		}

		bool SpeechGenerator::Start(Status::Task task, std::function<void()> run, std::string& error) {
			if (busy) {
				error = "Busy already";
				return false;
			}
			if (worker.joinable()) worker.join();
			cancelled = false;
			{
				std::lock_guard<std::mutex> lock(mutex);
				status.task = task;
				status.stage = "Starting";
				status.progress = -1.0f;
				status.failed = false;
				status.message.clear();
			}
			started = std::chrono::steady_clock::now();
			busy = true;
			worker = std::thread([this, run = std::move(run)] {
				std::string problem;
				try {
					run();
				}
				catch (const std::exception& e) {
					problem = e.what();
				}
				{
					std::lock_guard<std::mutex> lock(mutex);
					if (!problem.empty()) {
						status.failed = true;
						status.message = problem;
					}
					if (!status.message.empty()) std::cout << "Speech: " << status.message << "\n";
				}
				checked = false; // The files may be there now
				busy = false;
			});
			return true;
		}

		bool SpeechGenerator::Install(std::string& error) {
			if (!Plugins::IsEnabled(Plugins::SPEECH)) {
				error = "The Qwen3-TTS plugin is not enabled (Window > Plugins)";
				return false;
			}
			return Start(Status::Task::Install, [this] { RunInstall(); }, error);
		}

		void SpeechGenerator::RunInstall() {
			InstallFiles(PluginFolder(), DOWNLOADS, cancelled, [this](const std::string& stage, float progress) { SetStage(stage, progress); });
			std::lock_guard<std::mutex> lock(mutex);
			status.message = "The model is ready";
		}

		bool SpeechGenerator::Generate(const Request& request, std::string& error) {
			if (!Plugins::IsEnabled(Plugins::SPEECH)) {
				error = "The Qwen3-TTS plugin is not enabled (Window > Plugins)";
				return false;
			}
			if (const char* problem = ProgramProblem()) {
				error = problem;
				return false;
			}
			if (!busy) CheckFiles(true);
			if (missing != 0) {
				error = "The model is not downloaded yet (Window > Generate Speech)";
				return false;
			}
			if (Trimmed(request.text).empty()) {
				error = "Write what to say";
				return false;
			}
			if (SpokenSeconds(request.text) > LONGEST_SECONDS) {
				error = "The text is too long to say at once: two and a half minutes at most";
				return false;
			}
			if (!request.language.empty() && std::none_of(Languages().begin(), Languages().end(), [&](const char* l) { return request.language == l; })) {
				error = "Does not speak " + request.language;
				return false;
			}
			return Start(Status::Task::Generate, [this, request] { RunGenerate(request); }, error);
		}

		void SpeechGenerator::RunGenerate(Request request) {
#ifdef _WIN32
			const fs::path folder = PluginFolder();
			std::error_code failed;
			if (takesFolder.empty()) {
				// What an editor that crashed left is deleted
				for (const auto& entry : fs::directory_iterator(folder / "takes", failed)) {
					std::error_code e;
					const auto written = fs::last_write_time(entry.path(), e);
					if (!e && fs::file_time_type::clock::now() - written > std::chrono::hours(48)) fs::remove_all(entry.path(), e);
				}
				std::random_device random;
				takesFolder = folder / "takes" / std::to_string(random());
			}
			fs::create_directories(takesFolder, failed);

			if (request.seed < 0) request.seed = static_cast<int>(std::random_device{}() % 1000000u);
			request.voice = Trimmed(request.voice);
			if (request.voice.empty()) request.voice = "A natural, clear voice.";
			Take take;
			{
				std::lock_guard<std::mutex> lock(mutex);
				take.number = status.takes + 1;
			}
			take.request = request;
			take.file = takesFolder / ("take_" + std::to_string(take.number) + ".wav");
			const fs::path text = takesFolder / "text.txt", voice = takesFolder / "voice.txt";
			if (!WriteFile(text, request.text) || !WriteFile(voice, request.voice)) throw std::runtime_error("Cannot write to " + Utf8(takesFolder));

			// A voice that never finds its end is stopped
			const float expected = SpokenSeconds(request.text);
			std::string language = request.language.empty() ? "auto" : request.language;
			for (char& c : language) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			char number[32];
			std::vector<std::wstring> arguments = { L"--model", FromUtf8(DOWNLOADS[0].file).native(), L"--codec", FromUtf8(DOWNLOADS[1].file).native(),
				L"--text", text.native(), L"--voice", voice.native(), L"--language", FromUtf8(language).native(), L"--seed", std::to_wstring(request.seed) };
			std::snprintf(number, sizeof(number), "%.3f", std::clamp(request.variation, 0.1f, 1.5f));
			arguments.insert(arguments.end(), { L"--temperature", FromUtf8(number).native() });
			std::snprintf(number, sizeof(number), "%.1f", std::min(expected * 4.0f + 10.0f, LONGEST_SECONDS));
			arguments.insert(arguments.end(), { L"--max-seconds", FromUtf8(number).native(), L"--out", take.file.native() });
			if (request.processor) arguments.insert(arguments.end(), { L"--device", L"CPU" });

			SetStage("Loading the model");
			std::ofstream log(folder / "log.txt");
			std::string error, reason;
			bool outOfMemory = false;
			const int code = Run(ProgramFile(), arguments, folder, {}, cancelled, [&](const std::string& line) {
				log << line << "\n";
				log.flush();
				std::string lower;
				for (char c : line) lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				if (lower.find("outofdevicememory") != std::string::npos || lower.find("out of memory") != std::string::npos
					|| lower.find("failed to allocate") != std::string::npos) outOfMemory = true;
				if (line.compare(0, 9, "[speech] ") != 0) return;
				const std::string said = line.substr(9);
				if (said.compare(0, 6, "error ") == 0) reason = said.substr(6);
				else if (said == "speaking") SetStage("Speaking", 0.0f);
				else if (said.compare(0, 8, "seconds ") == 0) {
					std::snprintf(number, sizeof(number), "Speaking: %.1f s", std::atof(said.c_str() + 8));
					SetStage(number, std::min(static_cast<float>(std::atof(said.c_str() + 8)) / expected, 0.97f));
				}
				else if (said.compare(0, 5, "done ") == 0) take.seconds = static_cast<float>(std::atof(said.c_str() + 5));
			}, [] {}, error);
			if (cancelled) throw std::runtime_error("Stopped");
			if (code != 0 || take.seconds <= 0.0f || !fs::is_regular_file(take.file, failed)) {
				if (outOfMemory && !request.processor) {
					throw std::runtime_error("Ran out of video memory. Close other programs that use the graphics card, or turn on \"Use the processor\".");
				}
				std::snprintf(number, sizeof(number), code < 0 ? "0x%08X" : "%d", static_cast<unsigned>(code));
				throw std::runtime_error(!error.empty() ? error : !reason.empty() ? "Cannot say it: " + reason
					: "FoxSpeech.exe failed (" + std::string(number) + "): see " + Utf8(folder / "log.txt"));
			}

			{
				std::lock_guard<std::mutex> lock(mutex);
				takes.push_back(take);
				if (takes.size() > MOST_TAKES) {
					fs::remove(takes.front().file, failed);
					takes.erase(takes.begin());
				}
				status.takes = take.number;
				char message[96];
				std::snprintf(message, sizeof(message), "Take %d: %.1f s of speech, made in %.0f s", take.number, take.seconds,
					std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
				status.message = message;
			}
			if (!Trimmed(request.saveAs).empty()) {
				const std::string saved = Save(take.number, request.saveAs, error);
				if (saved.empty()) throw std::runtime_error(error);
				std::lock_guard<std::mutex> lock(mutex);
				status.message += ", saved as " + saved;
			}
#else
			(void)request;
			throw std::runtime_error("Only on Windows");
#endif
		}

		std::string SpeechGenerator::Save(int number, const std::string& name, std::string& error) {
			std::lock_guard<std::mutex> lock(mutex);
			const auto take = std::find_if(takes.begin(), takes.end(), [&](const Take& t) { return t.number == number; });
			if (take == takes.end()) {
				error = "There is no take " + std::to_string(number);
				return {};
			}
			const fs::path folder = Core::Project::ProjectRoot() / "Sounds" / "Speech";
			std::error_code failed;
			fs::create_directories(folder, failed);
			const std::string base = FileName(Trimmed(name).empty() ? take->request.text : name, "speech");
			std::string file = base;
			for (int i = 2; fs::exists(folder / (file + ".wav"), failed); i++) file = base + "_" + std::to_string(i);
			failed.clear();
			fs::copy_file(take->file, folder / (file + ".wav"), failed);
			if (failed) {
				error = "Cannot write " + Utf8(folder / (file + ".wav")) + ": " + failed.message();
				return {};
			}
			take->saved = "Sounds/Speech/" + file + ".wav";
			status.saves++;
			return take->saved;
		}

		void SpeechGenerator::Discard(int number) {
			std::lock_guard<std::mutex> lock(mutex);
			const auto take = std::find_if(takes.begin(), takes.end(), [&](const Take& t) { return t.number == number; });
			if (take == takes.end()) return;
			std::error_code error;
			fs::remove(take->file, error);
			takes.erase(take);
		}

		// --- The window ---

		std::string SpeechWindow::Description() const {
			if (ownDescription) return Trimmed(description);
			auto add = [](std::string& to, const std::string& what, const char* between) {
				if (what.empty()) return;
				if (!to.empty()) to += between;
				to += what;
			};
			// "A male voice of an elderly person, over 70 years old, with a low pitch. The timbre is raspy and hoarse. ..."
			std::string result = std::string(gender == 3 ? "An " : "A ") + (gender ? std::string(GENDERS[gender].words) + " voice" : "voice");
			if (age) result += std::string(age == 5 ? " of an " : " of a ") + AGES[age].words;
			if (pitch) result += std::string(", with ") + PITCHES[pitch].words;
			result += ".";
			if (timbre) result += std::string(" The timbre is ") + TIMBRES[timbre].words + ".";
			const std::string spoken = Trimmed(accent), who = Trimmed(voiceDetails), how = Trimmed(toneDetails);
			if (!spoken.empty()) result += " Speaks with a " + spoken + " accent.";
			if (!who.empty()) result += " The speaker: " + who + ".";
			std::string manner;
			add(manner, PACES[pace].words, " and ");
			add(manner, LOUDNESSES[loudness].words, " and ");
			std::string tone = emotion ? std::string(STRENGTHS[strength].words) + EMOTIONS[emotion].words : std::string();
			if (!manner.empty()) result += " Speaks " + manner + ".";
			if (!tone.empty()) result += " The tone is " + tone + ".";
			if (!how.empty()) result += " The delivery: " + how + ".";
			return !gender && !age && !pitch && !timbre && spoken.empty() && who.empty() && manner.empty() && tone.empty() && how.empty()
				? "A natural, clear voice." : result;
		}

		void SpeechWindow::Play(Audio::AudioEngine* audio, const SpeechGenerator::Take& take) {
			if (!audio) return;
			if (sound) audio->Stop(sound);
			sound = audio->Play(take.file.string(), {});
			playing = sound ? take.number : 0;
		}

		void SpeechWindow::DrawInstall(SpeechGenerator& generator) {
			ImGui::TextWrapped("The model is to be downloaded first: %s, into", Gigabytes(generator.BytesToDownload()).c_str());
			ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
			ImGui::TextWrapped("%s", Utf8(PluginFolder()).c_str());
			ImGui::PopStyleColor();
			ImGui::Spacing();
			ImGui::BulletText("Qwen3-TTS 1.7B VoiceDesign, by Alibaba (Apache 2.0)");
			ImGui::TextDisabled("      as converted for qwentts.cpp, from huggingface.co");
			ImGui::Spacing();
			if (ImGui::Button("Download")) {
				error.clear();
				generator.Install(error);
			}
		}

		void SpeechWindow::DrawVoice() {
			const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
			const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
			const float label = ImGui::CalcTextSize("Timbre").x + gap;
			ChoiceCombo("Gender", gender, GENDERS, half - label);
			ImGui::SameLine(half + ImGui::GetStyle().ItemSpacing.x + ImGui::GetCursorPosX());
			ChoiceCombo("Age", age, AGES, half - label);
			ChoiceCombo("Pitch", pitch, PITCHES, half - label);
			ImGui::SameLine(half + ImGui::GetStyle().ItemSpacing.x + ImGui::GetCursorPosX());
			ChoiceCombo("Timbre", timbre, TIMBRES, half - label);
			const float field = -ImGui::CalcTextSize("Details").x - gap;
			ImGui::SetNextItemWidth(field);
			ImGui::InputTextWithHint("Accent", "For example: Scottish", accent, sizeof(accent));
			ImGui::SetNextItemWidth(field);
			ImGui::InputTextWithHint("Details##voice", "Who is it? A sly old fox, a nervous guard...", voiceDetails, sizeof(voiceDetails));
		}

		void SpeechWindow::DrawTone() {
			const float gap = ImGui::GetStyle().ItemInnerSpacing.x;
			const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
			const float label = ImGui::CalcTextSize("Loudness").x + gap;
			ChoiceCombo("Emotion", emotion, EMOTIONS, half - label);
			ImGui::SameLine(half + ImGui::GetStyle().ItemSpacing.x + ImGui::GetCursorPosX());
			ImGui::BeginDisabled(emotion == 0);
			ChoiceCombo("Strength", strength, STRENGTHS, half - label);
			ImGui::EndDisabled();
			ChoiceCombo("Pace", pace, PACES, half - label);
			ImGui::SameLine(half + ImGui::GetStyle().ItemSpacing.x + ImGui::GetCursorPosX());
			ChoiceCombo("Loudness", loudness, LOUDNESSES, half - label);
			ImGui::SetNextItemWidth(-ImGui::CalcTextSize("Details").x - gap);
			ImGui::InputTextWithHint("Details##tone", "How is it said? Laughing, out of breath...", toneDetails, sizeof(toneDetails));
		}

		void SpeechWindow::DrawTakes(SpeechGenerator& generator, Audio::AudioEngine* audio, float uiScale) {
			const std::vector<SpeechGenerator::Take> takes = generator.GetTakes();
			if (takes.empty()) return;
			ImGui::SeparatorText("Takes");
			if (!audio) ImGui::TextDisabled("No audio device: they cannot be played");
			for (const SpeechGenerator::Take& take : takes) {
				ImGui::PushID(take.number);
				const bool isPlaying = playing == take.number;
				ImGui::BeginDisabled(!audio);
				if (ImGui::Button(isPlaying ? "Stop" : "Play", ImVec2(48.0f * uiScale, 0.0f))) {
					if (isPlaying) {
						audio->Stop(sound);
						sound = 0;
						playing = 0;
					}
					else {
						Play(audio, take);
					}
				}
				ImGui::EndDisabled();
				ImGui::SameLine();
				if (ImGui::Button("Save...")) {
					naming = naming == take.number ? 0 : take.number;
					Copy(name, sizeof(name), FileName(take.request.text, "speech"));
				}
				ImGui::SameLine();
				if (ImGui::Button("Use")) {
					// Its text and voice again, with its seed: change a word, or the tone, and generate
					Copy(text, sizeof(text), take.request.text);
					Copy(description, sizeof(description), take.request.voice);
					ownDescription = true;
					randomSeed = false;
					seed = take.request.seed;
					variation = take.request.variation;
					language = 0;
					for (size_t i = 0; i < SpeechGenerator::Languages().size(); i++) {
						if (take.request.language == SpeechGenerator::Languages()[i]) language = static_cast<int>(i) + 1;
					}
				}
				ImGui::SetItemTooltip("Puts its text, voice and seed back above, to go on from it");
				ImGui::SameLine();
				if (ImGui::Button("X")) {
					if (isPlaying && audio) {
						audio->Stop(sound);
						sound = 0;
						playing = 0;
					}
					generator.Discard(take.number);
				}
				ImGui::SetItemTooltip("Deletes the take (not what is saved of it)");
				ImGui::SameLine();
				ImGui::Text("%d: %.1f s", take.number, take.seconds);
				if (ImGui::IsItemHovered()) {
					ImGui::BeginTooltip();
					ImGui::PushTextWrapPos(360.0f * uiScale);
					ImGui::TextUnformatted(take.request.text.c_str());
					ImGui::Separator();
					ImGui::TextDisabled("%s", take.request.voice.c_str());
					ImGui::TextDisabled("Seed %d", take.request.seed);
					ImGui::PopTextWrapPos();
					ImGui::EndTooltip();
				}
				ImGui::SameLine();
				ImGui::TextDisabled("%s", Trimmed(take.request.text).c_str());
				if (naming == take.number) {
					ImGui::SetNextItemWidth(-ImGui::CalcTextSize(".wav  Save").x - ImGui::GetStyle().FramePadding.x * 2.0f - ImGui::GetStyle().ItemSpacing.x * 2.0f);
					const bool entered = ImGui::InputText("##name", name, sizeof(name), ImGuiInputTextFlags_EnterReturnsTrue);
					ImGui::SameLine();
					ImGui::TextDisabled(".wav");
					ImGui::SameLine();
					if (ImGui::Button("Save") || entered) {
						error.clear();
						notice.clear();
						const std::string file = generator.Save(take.number, name, error);
						if (!file.empty()) {
							notice = "Saved " + file;
							naming = 0;
						}
					}
				}
				if (!take.saved.empty()) ImGui::TextColored(ImVec4(0.6f, 0.9f, 0.6f, 1.0f), "%s", take.saved.c_str());
				ImGui::PopID();
			}
		}

		void SpeechWindow::Draw(bool* open, SpeechGenerator& generator, Audio::AudioEngine* audio, const std::function<void(const std::string&)>& saved,
			float uiScale) {
			const SpeechGenerator::Status status = generator.GetStatus();
			const bool busy = status.task != SpeechGenerator::Status::Task::None;
			if (sound && (!audio || !audio->IsPlaying(sound))) {
				sound = 0;
				playing = 0;
			}
			if (status.takes != takesSeen) {
				takesSeen = status.takes;
				const auto takes = generator.GetTakes();
				if (*open && playWhenDone && !takes.empty()) Play(audio, takes.front());
			}
			if (status.saves != savesSeen) {
				savesSeen = status.saves;
				for (const auto& take : generator.GetTakes()) {
					if (!take.saved.empty()) {
						saved(take.saved);
						break;
					}
				}
			}
			if (!*open) return;
			if (!ImGui::Begin("Generate Speech", open)) {
				ImGui::End();
				return;
			}

			const char* programProblem = SpeechGenerator::ProgramProblem();
			if (programProblem) {
				ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.65f, 0.35f, 1.0f));
				ImGui::TextWrapped("%s", programProblem);
				ImGui::PopStyleColor();
			}
			if (status.task == SpeechGenerator::Status::Task::Install || (!busy && !generator.IsInstalled())) {
				if (busy) {
					ImGui::TextWrapped("%s", status.stage.c_str());
					ImGui::ProgressBar(status.progress >= 0.0f ? status.progress : -static_cast<float>(ImGui::GetTime()), ImVec2(-FLT_MIN, 0.0f));
					if (ImGui::Button("Cancel")) generator.Cancel();
				}
				else {
					DrawInstall(generator);
					if (!error.empty() || !status.message.empty()) {
						ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.4f, 1.0f));
						ImGui::TextWrapped("%s", !error.empty() ? error.c_str() : status.message.c_str());
						ImGui::PopStyleColor();
					}
				}
				ImGui::End();
				return;
			}

			// --- What to say ---

			ImGui::TextUnformatted("What to say");
			ImGui::InputTextMultiline("##text", text, sizeof(text), ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * 4.5f), ImGuiInputTextFlags_WordWrap);
			const auto& languages = SpeechGenerator::Languages();
			ImGui::SetNextItemWidth(-ImGui::CalcTextSize("Language").x - ImGui::GetStyle().ItemInnerSpacing.x);
			if (ImGui::BeginCombo("Language", language == 0 ? "As the text is" : languages[language - 1])) {
				for (int i = 0; i <= static_cast<int>(languages.size()); i++) {
					if (ImGui::Selectable(i == 0 ? "As the text is" : languages[i - 1], i == language)) language = i;
				}
				ImGui::EndCombo();
			}

			// --- The voice and its tone ---

			if (!ownDescription) {
				ImGui::SeparatorText("Voice");
				ImGui::SetNextItemWidth(-FLT_MIN);
				if (ImGui::BeginCombo("##preset", "Start from a character...")) {
					for (const Preset& preset : PRESETS) {
						if (!ImGui::Selectable(preset.name)) continue;
						gender = preset.gender;
						age = preset.age;
						pitch = preset.pitch;
						timbre = preset.timbre;
						Copy(accent, sizeof(accent), preset.accent);
						Copy(voiceDetails, sizeof(voiceDetails), preset.details);
						emotion = preset.emotion;
						strength = preset.strength;
						pace = preset.pace;
						loudness = preset.loudness;
						Copy(toneDetails, sizeof(toneDetails), preset.toneDetails);
					}
					ImGui::EndCombo();
				}
				DrawVoice();
				ImGui::SeparatorText("Tone");
				DrawTone();
			}
			else {
				ImGui::SeparatorText("Voice and tone");
				ImGui::InputTextMultiline("##description", description, sizeof(description), ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * 6.5f),
					ImGuiInputTextFlags_WordWrap);
			}
			bool own = ownDescription;
			if (ImGui::Checkbox("Write the description myself", &own)) {
				if (own) Copy(description, sizeof(description), Description());
				ownDescription = own;
			}
			if (!ownDescription) {
				ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
				ImGui::TextWrapped("%s", Description().c_str());
				ImGui::PopStyleColor();
			}

			// --- Making it ---

			ImGui::SeparatorText("Generate");
			ImGui::Checkbox("A new voice each time", &randomSeed);
			ImGui::SetItemTooltip("Many voices fit a description: the seed picks one. Turn this off to keep the seed\nof a take you like (its Use button does that too)");
			if (!randomSeed) {
				ImGui::SameLine();
				ImGui::SetNextItemWidth(-ImGui::CalcTextSize("Seed").x - ImGui::GetStyle().ItemInnerSpacing.x);
				ImGui::InputInt("Seed", &seed);
				seed = std::max(seed, 0);
			}
			ImGui::SetNextItemWidth(-ImGui::CalcTextSize("Variation").x - ImGui::GetStyle().ItemInnerSpacing.x);
			ImGui::SliderFloat("Variation", &variation, 0.3f, 1.3f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			ImGui::SetItemTooltip("Low: even and safe. High: livelier, but it may stumble. 0.9 is the model's own");
			ImGui::Checkbox("Play when done", &playWhenDone);
			ImGui::SameLine();
			ImGui::Checkbox("Use the processor", &processor);
			ImGui::SetItemTooltip("Needs no video memory: for when the scene fills the graphics card, or a laptop is on\nbattery. Otherwise the graphics card is faster");

			if (busy) {
				ImGui::ProgressBar(status.progress >= 0.0f ? status.progress : -static_cast<float>(ImGui::GetTime()), ImVec2(-FLT_MIN, 0.0f), status.stage.c_str());
				if (ImGui::Button("Cancel", ImVec2(-FLT_MIN, 0.0f))) generator.Cancel();
			}
			else {
				ImGui::BeginDisabled(programProblem || Trimmed(text).empty());
				if (ImGui::Button("Generate", ImVec2(-FLT_MIN, 0.0f))) {
					SpeechGenerator::Request request;
					request.text = text;
					request.voice = Description();
					request.language = language == 0 ? "" : languages[language - 1];
					request.seed = randomSeed ? -1 : seed;
					request.variation = variation;
					request.processor = processor;
					error.clear();
					notice.clear();
					generator.Generate(request, error);
				}
				ImGui::EndDisabled();
				const std::string& message = !error.empty() ? error : !notice.empty() ? notice : status.message;
				if (!message.empty()) {
					const bool bad = !error.empty() || (notice.empty() && status.failed);
					ImGui::PushStyleColor(ImGuiCol_Text, bad ? ImVec4(1.0f, 0.45f, 0.4f, 1.0f) : ImVec4(0.6f, 0.9f, 0.6f, 1.0f));
					ImGui::TextWrapped("%s", message.c_str());
					ImGui::PopStyleColor();
				}
			}
			DrawTakes(generator, audio, uiScale);
			ImGui::End();
		}
	}
}
