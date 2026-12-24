# qwentts.cpp in Fox Engine

`FoxSpeech.exe`: says a text with Alibaba's Qwen3-TTS 1.7B VoiceDesign, in a voice made from a description of it. The
editor's Qwen3-TTS plugin runs it (`FoxVulkanPathTracer/Editor/Speech.cpp`).

* `src/`: [qwentts.cpp](https://github.com/ServeurpersoCom/qwentts.cpp) (MIT, `LICENSE`), commit
  `f7e9ad57e01b2fb6a3f55785d683e09a19cc0153`, unchanged. Without its tools, server and tests.
* `ggml/`: [its ggml](https://github.com/ServeurpersoCom/ggml) (MIT, `ggml/LICENSE`), commit
  `9b044a1dabb929ba14444fab3fdff5ddebe067ee`, unchanged. Only its processor (x86) and Vulkan parts.
* `FoxSpeech.cpp`, `CMakeLists.txt`, `build.cmd`, `FoxSpeech.vcxproj`: Fox Engine's own.

`FoxSpeech.vcxproj` is part of the engine's solution and runs `build.cmd`, which builds it with CMake and Ninja (Visual
Studio's "C++ CMake tools for Windows", else those in `PATH`) and the Vulkan SDK's `glslc`. The first build takes a few
minutes, as ggml has hundreds of shaders; after that only what changed is built. The program is always optimized, and
needs a processor with AVX2.

The model (Apache 2.0) is not here: the plugin downloads it, from
[Serveurperso/Qwen3-TTS-GGUF](https://huggingface.co/Serveurperso/Qwen3-TTS-GGUF).
