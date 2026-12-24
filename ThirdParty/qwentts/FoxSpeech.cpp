// FoxSpeech.exe: says a text with Qwen3-TTS, in a voice made from a description, and writes it as a WAV file (24 kHz, mono).
// Fox Engine's own; the rest of this folder is qwentts.cpp (README.md). The editor's Editor/Speech.cpp runs it: a program of
// its own, so that its video memory is freed when it ends and that it cannot take the editor down.
//
// It prints lines the editor reads: "[speech] loading", "[speech] device <name>", "[speech] speaking",
// "[speech] seconds <how much is said so far>", "[speech] done <seconds>", or "[speech] error <why>".

#include "backend.h"
#include "audio-io.h"
#include "qwen.h"
#include "utf8.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {
    bool ReadText(const char* path, std::string& text) {
        FILE* file = utf8_fopen(path, "rb");
        if (!file) return false;
        char buffer[4096];
        size_t count;
        while ((count = fread(buffer, 1, sizeof(buffer), file)) > 0) text.append(buffer, count);
        fclose(file);
        utf8_normalize(text);
        return true;
    }

    int Fail(const std::string& why) {
        printf("[speech] error %s\n", why.c_str());
        fflush(stdout);
        return 1;
    }

    // The library's log. It says how many frames are made (12.5 a second), as "[Pipeline] Generated 16 frames"
    void Log(qt_log_level level, const char* message, void*) {
        int frames = 0;
        if (sscanf(message, "[Pipeline] Generated %d frames", &frames) == 1) printf("[speech] seconds %.2f\n", frames / 12.5);
        else if (level >= QT_LOG_INFO) printf("%s\n", message);
        fflush(stdout);
    }
}

int main(int argc, char** argv) {
    utf8_init(&argc, &argv);
    const char *model = nullptr, *codec = nullptr, *textFile = nullptr, *voiceFile = nullptr, *out = nullptr, *language = "auto", *device = nullptr;
    qt_tts_params params;
    qt_tts_default_params(&params);
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string name = argv[i];
        const char* value = argv[i + 1];
        if (name == "--model") model = value;
        else if (name == "--codec") codec = value;
        else if (name == "--text") textFile = value;       // UTF-8 files: what to say, and the voice's description
        else if (name == "--voice") voiceFile = value;
        else if (name == "--language") language = value;
        else if (name == "--device") device = value;       // "CPU"; else the best graphics card
        else if (name == "--seed") params.seed = atoll(value);
        else if (name == "--temperature") params.temperature = params.subtalker_temperature = static_cast<float>(atof(value));
        else if (name == "--max-seconds") params.max_new_tokens = static_cast<int>(atof(value) * 12.5);
        else if (name == "--out") out = value;
        else return Fail("unknown argument " + name);
    }
    if (!model || !codec || !textFile || !voiceFile || !out) return Fail("needs --model --codec --text --voice --out");
    std::string text, voice;
    if (!ReadText(textFile, text) || text.empty()) return Fail("cannot read the text");
    if (!ReadText(voiceFile, voice) || voice.empty()) return Fail("cannot read the description of the voice");

    qt_log_set(Log, nullptr); // To the standard output too: the editor reads one
    printf("[speech] loading\n");
    fflush(stdout);
    qt_init_params init;
    qt_init_default_params(&init);
    init.talker_path = model;
    init.codec_path = codec;
    init.device = device;
    qt_context* context = qt_init(&init);
    if (!context) return Fail(qt_last_error());

    params.text = text.c_str();
    params.lang = language;
    params.instruct = voice.c_str();
    printf("[speech] speaking\n");
    fflush(stdout);
    qt_audio audio = {};
    const qt_status status = qt_synthesize(context, &params, &audio);
    if (status != QT_STATUS_OK) return Fail(qt_last_error());
    if (audio.n_samples <= 0) return Fail("the model said nothing");
    if (!audio_write_wav(out, audio.samples, audio.n_samples, audio.sample_rate, WAV_S16)) return Fail("cannot write the sound");
    printf("[speech] done %.2f\n", static_cast<double>(audio.n_samples) / audio.sample_rate);
    qt_audio_free(&audio);
    qt_free(context);
    return 0;
}
