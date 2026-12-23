@echo off
rem Manual shader build. The Visual Studio project compiles these automatically
rem (see the CompileSlangShaders target in FoxVulkanPathTracer.vcxproj) - keep the two lists in sync.
rem Requires the Vulkan SDK, which provides slangc.
setlocal
cd /d "%~dp0"
set SLANGC="%VULKAN_SDK%\Bin\slangc.exe"
set OPTIONS=-entry main -profile spirv_1_5 -target spirv

rem Ray tracing pipeline
%SLANGC% raygen.slang -stage raygeneration %OPTIONS% -o raygen.spv || goto :error
rem Variant with shader execution reordering, used on GPUs that support it
%SLANGC% raygen.slang -stage raygeneration %OPTIONS% -DFOX_SER=1 -o raygen_ser.spv || goto :error
%SLANGC% miss.slang -stage miss %OPTIONS% -o miss.spv || goto :error
%SLANGC% shadowmiss.slang -stage miss %OPTIONS% -o shadowmiss.spv || goto :error
%SLANGC% closest_hit.slang -stage closesthit %OPTIONS% -o closest_hit.spv || goto :error
%SLANGC% any_hit.slang -stage anyhit %OPTIONS% -o any_hit.spv || goto :error
rem Variants that read the cluster ID of hits, used on GPUs with cluster acceleration structures
rem (An older slangc knows the cluster ID instruction by its old name: a second try with FOX_SPIRV_OLD_CLUSTER_NAMES)
%SLANGC% raygen.slang -stage raygeneration %OPTIONS% -DFOX_CLUSTERS=1 -o raygen_clusters.spv >nul 2>&1 || %SLANGC% raygen.slang -stage raygeneration %OPTIONS% -DFOX_CLUSTERS=1 -DFOX_SPIRV_OLD_CLUSTER_NAMES=1 -o raygen_clusters.spv || goto :error
%SLANGC% raygen.slang -stage raygeneration %OPTIONS% -DFOX_SER=1 -DFOX_CLUSTERS=1 -o raygen_ser_clusters.spv >nul 2>&1 || %SLANGC% raygen.slang -stage raygeneration %OPTIONS% -DFOX_SER=1 -DFOX_CLUSTERS=1 -DFOX_SPIRV_OLD_CLUSTER_NAMES=1 -o raygen_ser_clusters.spv || goto :error
%SLANGC% closest_hit.slang -stage closesthit %OPTIONS% -DFOX_CLUSTERS=1 -o closest_hit_clusters.spv || goto :error
%SLANGC% any_hit.slang -stage anyhit %OPTIONS% -DFOX_CLUSTERS=1 -o any_hit_clusters.spv || goto :error

rem Tone mapping
%SLANGC% tonemapping_mesh.slang -stage mesh %OPTIONS% -o tonemapping_mesh.spv || goto :error
%SLANGC% tonemapping_frag.slang -stage fragment %OPTIONS% -o tonemapping_frag.spv || goto :error

rem Editor overlay (gizmos)
%SLANGC% overlay_vert.slang -stage vertex %OPTIONS% -o overlay_vert.spv || goto :error
%SLANGC% overlay_frag.slang -stage fragment %OPTIONS% -o overlay_frag.spv || goto :error

rem Outlines of objects
%SLANGC% outline_mask_vert.slang -stage vertex %OPTIONS% -o outline_mask_vert.spv || goto :error
%SLANGC% outline_mask_frag.slang -stage fragment %OPTIONS% -o outline_mask_frag.spv || goto :error
%SLANGC% outline_vert.slang -stage vertex %OPTIONS% -o outline_vert.spv || goto :error
%SLANGC% outline_frag.slang -stage fragment %OPTIONS% -o outline_frag.spv || goto :error

rem The hybrid path tracer's raster (cluster culling, visibility buffer, depth pyramid)
%SLANGC% hybrid_cull.slang -stage compute %OPTIONS% -DPASS=0 -o hybrid_cull_instances.spv || goto :error
%SLANGC% hybrid_cull.slang -stage compute %OPTIONS% -DPASS=1 -o hybrid_cull_clusters.spv || goto :error
%SLANGC% hybrid_cull.slang -stage compute %OPTIONS% -DPASS=2 -o hybrid_cull_candidates.spv || goto :error
%SLANGC% hybrid_cull.slang -stage compute %OPTIONS% -DPASS=3 -o hybrid_cull_large.spv || goto :error
%SLANGC% hybrid_hiz.slang -stage compute %OPTIONS% -o hybrid_hiz.spv || goto :error
%SLANGC% hybrid_swraster.slang -stage compute %OPTIONS% -o hybrid_swraster.spv || goto :error
%SLANGC% hybrid_resolve.slang -stage compute %OPTIONS% -o hybrid_resolve.spv || goto :error
%SLANGC% hybrid_raster_vert.slang -stage vertex %OPTIONS% -o hybrid_raster_vert.spv || goto :error
%SLANGC% hybrid_raster_frag.slang -stage fragment %OPTIONS% -o hybrid_raster_frag.spv || goto :error
%SLANGC% hybrid_raster_frag.slang -stage fragment %OPTIONS% -DMASKED=1 -o hybrid_raster_frag_masked.spv || goto :error

rem Skinning
%SLANGC% skinning.slang -stage compute %OPTIONS% -o skinning.spv || goto :error

rem Bloom (post processing)
%SLANGC% bloom.slang -stage compute %OPTIONS% -DPASS=0 -o bloom_prefilter.spv || goto :error
%SLANGC% bloom.slang -stage compute %OPTIONS% -DPASS=1 -o bloom_down.spv || goto :error
%SLANGC% bloom.slang -stage compute %OPTIONS% -DPASS=2 -o bloom_up.spv || goto :error

rem Texture compression (BC7)
%SLANGC% bc7_compress.slang -stage compute %OPTIONS% -DPASS=0 -o bc7_compress_blocks.spv || goto :error
%SLANGC% bc7_compress.slang -stage compute %OPTIONS% -DPASS=1 -o bc7_compress_check.spv || goto :error

rem Denoisers
for %%S in (accumulate svgf_temporal svgf_variance svgf_atrous svgf_modulate dlss_prepare) do (
    %SLANGC% %%S.slang -stage compute %OPTIONS% -o %%S.spv || goto :error
)

echo All shaders compiled.
exit /b 0

:error
echo Shader compilation failed.
exit /b 1
