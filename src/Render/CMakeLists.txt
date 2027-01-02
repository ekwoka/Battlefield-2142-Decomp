# The enhanced mode's ray tracing on the CPU (the BVH, its traversal, BMA,
# RTAO's reference and the image metrics): no GPU, so the tests always
# build it. rtbench measures it on synthetic scenes (README in its folder).
find_package(Threads REQUIRED)
add_library(RayTracing STATIC
	Enhanced/RayTracing/RtScene.cpp
	Enhanced/RayTracing/RtBma.cpp
	Enhanced/RayTracing/RtAo.cpp
	Enhanced/RayTracing/RtBlueNoise.cpp
	Enhanced/RayTracing/RtTestScenes.cpp
	Enhanced/RayTracing/RtLevel.cpp
)
target_include_directories(RayTracing PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(RayTracing PUBLIC Threads::Threads Geometry)
add_executable(rtbench Enhanced/RayTracing/rtbench.cpp PngWriter.cpp)
target_link_libraries(rtbench PRIVATE RayTracing zlibstatic)

# The renderer needs SDL3 (brew install sdl3) and the shader tools
# (brew install glslang spirv-cross); without SDL3 it is skipped.
find_package(SDL3 CONFIG QUIET)
if(NOT SDL3_FOUND)
	message(STATUS "SDL3 not found: building without the renderer")
	return()
endif()
include(${PROJECT_SOURCE_DIR}/cmake/Shaders.cmake)

add_library(Render STATIC
	GpuContext.cpp
	LevelRenderer.cpp
	LevelRendererPost.cpp
	Enhanced/LevelRendererEnhanced.cpp
	Enhanced/LevelRendererRt.cpp
	Enhanced/RayTracing/RtGpu.cpp
	PngWriter.cpp
)
target_include_directories(Render PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(Render PUBLIC SDL3::SDL3 RayTracing Geometry Texture Terrain Scene World Animation Effects Hud IO PRIVATE zlibstatic)
# rtbench --gpu: the same views through the compute shaders (RtGpu).
target_link_libraries(rtbench PRIVATE Render)
target_compile_definitions(rtbench PRIVATE RTBENCH_GPU=1)
bf2142_embed_shaders(Render
	Shaders/mesh.vert
	Shaders/mesh.frag
	Shaders/terrain.vert
	Shaders/terrain.frag
	Shaders/surrounding.frag
	Shaders/water.vert
	Shaders/water.frag
	Shaders/road.vert
	Shaders/road.frag
	Shaders/roadmesh.vert
	Shaders/decal.vert
	Shaders/decal.frag
	Shaders/undergrowth.vert
	Shaders/undergrowth.frag
	Shaders/particle.vert
	Shaders/particle.frag
	Shaders/shimmer.frag
	Shaders/ui.vert
	Shaders/ui.frag
	Shaders/shadowcaster.frag
	Shaders/camo.frag
	Shaders/sky.frag
	Shaders/fullscreen.vert
	Shaders/bloom.frag
	Shaders/post.frag
	# The enhanced mode's (not retail; Enhanced/LevelRendererEnhanced.cpp):
	# its passes, and the lit shaders' variants (name=shader+edits).
	Shaders/Enhanced/depth.frag
	Shaders/Enhanced/shadow_depth_copy.frag
	Shaders/Enhanced/gbuffer.frag
	Shaders/Enhanced/motion.vert
	Shaders/Enhanced/motion.frag
	Shaders/Enhanced/gtao.frag
	Shaders/Enhanced/aoblur.frag
	Shaders/Enhanced/taa.frag
	# Ray-traced AO and BMA (compute; Enhanced/RayTracing/RtGpu.cpp).
	Shaders/Enhanced/rtao.comp
	Shaders/Enhanced/bma_sample.comp
	Shaders/Enhanced/bma_map.comp
	Shaders/Enhanced/rtao_temporal.comp
	Shaders/Enhanced/rtao_atrous.comp
	Shaders/Enhanced/rtao_downsample.comp
	Shaders/Enhanced/rtao_upsample.comp
	Shaders/Enhanced/rtao_halfblur.comp
	Shaders/Enhanced/rt_skin.comp
	enh_mesh.frag=Shaders/mesh.frag+Shaders/Enhanced/mesh.frag.patch
	enh_terrain.frag=Shaders/terrain.frag+Shaders/Enhanced/terrain.frag.patch
	enh_road.frag=Shaders/road.frag+Shaders/Enhanced/road.frag.patch
	enh_undergrowth.frag=Shaders/undergrowth.frag+Shaders/Enhanced/undergrowth.frag.patch
	enh_particle.vert=Shaders/particle.vert+Shaders/Enhanced/particle.vert.patch
	enh_particle.frag=Shaders/particle.frag+Shaders/Enhanced/particle.frag.patch
	enh_particle_vs.vert=Shaders/particle.vert+Shaders/Enhanced/particle_vs.vert.patch
	enh_particle_vs.frag=Shaders/particle.frag+Shaders/Enhanced/particle_vs.frag.patch
)

# partbench (Enhanced/partbench.cpp): the particle pass's cascade shadows,
# per pixel and per vertex, timed on this machine's GPU (Enhanced/particle-measure.sh).
add_executable(partbench Enhanced/partbench.cpp)
target_link_libraries(partbench PRIVATE Render)
