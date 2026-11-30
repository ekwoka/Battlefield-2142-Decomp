# Shaders are written once in GLSL (Vulkan dialect) and compiled at build
# time to SPIR-V (Vulkan) with glslangValidator and to Metal Shading Language
# with spirv-cross, the same route SDL_shadercross takes. Metal resource
# indices follow the GLSL binding numbers (--msl-decoration-binding), which
# is how SDL binds them; by default spirv-cross numbers them by first use. Both are embedded
# into the target as byte arrays in EmbeddedShaders.h.
find_program(GLSLANG_VALIDATOR glslangValidator)
find_program(SPIRV_CROSS spirv-cross)

function(bf2142_embed_shaders target)
	if(NOT GLSLANG_VALIDATOR OR NOT SPIRV_CROSS)
		message(FATAL_ERROR "glslangValidator and spirv-cross are needed to build ${target} (brew install glslang spirv-cross)")
	endif()
	set(dir ${CMAKE_CURRENT_BINARY_DIR}/shaders)
	set(outputs)
	# Shared GLSL (#include "x.glsl" beside the shaders) rebuilds them all.
	file(GLOB includes ${CMAKE_CURRENT_SOURCE_DIR}/Shaders/*.glsl ${CMAKE_CURRENT_SOURCE_DIR}/Shaders/Enhanced/*.glsl)
	foreach(source ${ARGN})
		# "name=shader+edits": a variant of `shader` with the edits applied
		# (cmake/ShaderVariant.cmake), its includes found in Shaders/Enhanced
		# and Shaders.
		if(source MATCHES "^([^=]+)=([^+]+)\\+(.+)$")
			set(name ${CMAKE_MATCH_1})
			set(input ${dir}/variants/${name})
			set(base ${CMAKE_CURRENT_SOURCE_DIR}/${CMAKE_MATCH_2})
			set(edits ${CMAKE_CURRENT_SOURCE_DIR}/${CMAKE_MATCH_3})
			add_custom_command(OUTPUT ${input}
				COMMAND ${CMAKE_COMMAND} -DSOURCE=${base} -DEDITS=${edits} -DOUTPUT=${input} -P ${PROJECT_SOURCE_DIR}/cmake/ShaderVariant.cmake
				DEPENDS ${base} ${edits} ${PROJECT_SOURCE_DIR}/cmake/ShaderVariant.cmake
				COMMENT "Making shader variant ${name}"
				VERBATIM)
			set(includeDirs -I${CMAKE_CURRENT_SOURCE_DIR}/Shaders/Enhanced -I${CMAKE_CURRENT_SOURCE_DIR}/Shaders)
		else()
			get_filename_component(name ${source} NAME)
			set(input ${CMAKE_CURRENT_SOURCE_DIR}/${source})
			set(includeDirs)
		endif()
		set(spv ${dir}/${name}.spv)
		set(msl ${dir}/${name}.msl)
		# The SPIR-V's reflection (its uniform blocks' sizes: tests/ShaderUniformsTest.cpp).
		set(json ${dir}/${name}.json)
		# A compute shader's resources are numbered differently per backend
		# (SDL_CreateGPUComputePipeline), so its Metal build is compiled again
		# with BF2142_MSL defined (Shaders/Enhanced/rt_layout.glsl).
		set(mslInput ${spv})
		set(mslCompile)
		if(name MATCHES "\\.comp$")
			set(mslInput ${dir}/${name}.msl.spv)
			set(mslCompile COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.0 --quiet -DBF2142_MSL ${includeDirs} -o ${mslInput} ${input})
		endif()
		add_custom_command(OUTPUT ${spv} ${msl} ${json}
			COMMAND ${CMAKE_COMMAND} -E make_directory ${dir}
			COMMAND ${GLSLANG_VALIDATOR} -V --target-env vulkan1.0 --quiet ${includeDirs} -o ${spv} ${input}
			${mslCompile}
			COMMAND ${SPIRV_CROSS} --msl --msl-version 20100 --msl-decoration-binding --output ${msl} ${mslInput}
			COMMAND ${SPIRV_CROSS} ${spv} --reflect --output ${json}
			DEPENDS ${input} ${includes}
			COMMENT "Compiling shader ${name}"
			VERBATIM)
		list(APPEND outputs ${spv} ${msl})
	endforeach()
	string(REPLACE ";" "|" inputs "${outputs}")
	set(header ${dir}/EmbeddedShaders.h)
	add_custom_command(OUTPUT ${header}
		COMMAND ${CMAKE_COMMAND} -DOUTPUT=${header} "-DINPUTS=${inputs}" -P ${PROJECT_SOURCE_DIR}/cmake/EmbedFiles.cmake
		DEPENDS ${outputs} ${PROJECT_SOURCE_DIR}/cmake/EmbedFiles.cmake
		COMMENT "Embedding shaders"
		VERBATIM)
	target_sources(${target} PRIVATE ${header})
	target_include_directories(${target} PRIVATE ${dir})
endfunction()
