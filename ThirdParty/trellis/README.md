# trellis.cpp in Fox Engine

`FoxTrellis.exe`: turns images into a textured 3D model (.glb) with Microsoft's TRELLIS.2. The editor's TRELLIS.2
plugin runs it (`FoxVulkanPathTracer/Editor/Trellis.cpp`).

The sources are those of [trellis.cpp](https://github.com/pwilkin/trellis.cpp) (MIT, `LICENSE`), commit
`7c600c64b547fddb989c66df0b1cb045add788ed`: the command line program and what it needs. The latest release then (v0.8.1)
had no multi-view (side and back images) yet.

`FoxTrellis.vcxproj` is part of the engine's solution. It does not build ggml: it links to the CUDA build of it in
trellis.cpp's v0.8.1 release (`ggml*.dll`, which the plugin downloads), through import libraries made from `ggml/*.def`.
`ggml/include` are the headers of the same ggml (pwilkin/ggml `f8697b33795db2ee6a2569b40853ca6aaa69f9b9`). Another ggml
needs both again. The two custom kernels (`shaders/*.comp`) run with Vulkan, as no CUDA compiler is needed then.

Changed here, marked "Fox Engine" in the source:

* `src/decimate_qem_vk.cpp`: the edges are sorted on all cores instead of counted in a `std::unordered_map`, and the
  results are read from cached memory. Simplifying a res-1024 mesh (20 million triangles) took many minutes, now 20 s.
