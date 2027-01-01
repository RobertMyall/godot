/**************************************************************************/
/*  fsr3.h                                                                */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#pragma once

#include "servers/rendering/renderer_rd/shaders/effects/fsr3/fsr3_accumulate_pass.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/fsr3/fsr3_luma_instability_pass.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/fsr3/fsr3_luma_pyramid_pass.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/fsr3/fsr3_prepare_inputs_pass.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/fsr3/fsr3_prepare_reactivity_pass.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/fsr3/fsr3_rcas_pass.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/fsr3/fsr3_shading_change_pass.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/effects/fsr3/fsr3_shading_change_pyramid_pass.glsl.gen.h"

// AMD's FSR 3.1 upscaler (no generated frames). AMD's shaders are used as they are, in
// thirdparty/amd-fsr3-upscaler; this class does the work of AMD's ffx_fsr3upscaler.cpp directly on RD.

namespace RendererRD {

class FSR3Context {
public:
	// Matches cbFSR3UPSCALER_t in ffx_fsr3upscaler_callbacks_glsl.h.
	struct Constants {
		int32_t render_size[2] = {};
		int32_t previous_render_size[2] = {};
		int32_t upscale_size[2] = {};
		int32_t previous_upscale_size[2] = {};
		int32_t max_render_size[2] = {};
		int32_t max_upscale_size[2] = {};
		float device_to_view_depth[4] = {};
		float jitter[2] = {};
		float previous_jitter[2] = {};
		float motion_vector_scale[2] = {};
		float downscale_factor[2] = {};
		float motion_vector_jitter_cancellation[2] = {};
		float tan_half_fov = 0.0f;
		float jitter_phase_count = 0.0f;
		float delta_time = 0.0f;
		float delta_pre_exposure = 1.0f;
		float view_space_to_meters_factor = 1.0f;
		float frame_index = 0.0f;
		float velocity_factor = 1.0f;
		float reactiveness_scale = 1.0f;
		float shading_change_scale = 1.0f;
		float accumulation_added_per_frame = 1.0f / 3.0f;
		float min_disocclusion_accumulation = -1.0f / 3.0f;
		float pad[3] = {};
		float reprojection_matrix[16] = {};
	};
	static_assert(sizeof(Constants) == 224);

	Size2i render_size;
	Size2i upscale_size;
	Constants constants;
	bool first_frame = true;
	uint32_t resource_frame = 0;

	// Pairs are this frame's and the last one's, by turns.
	RID accumulation[2];
	RID luma[2];
	RID luma_history[2];
	RID upscaled[2];

	RID intermediate; // The farthest depth, then the luma instability.
	RID dilated_reactive_masks;
	RID dilated_motion_vectors;
	RID dilated_depth;
	RID previous_nearest_depth;
	RID shading_change;
	RID spd_mips;
	LocalVector<RID> spd_mip_slices;
	RID farthest_depth_mip1;
	RID new_locks;
	RID spd_atomic;
	RID frame_info;

	RID constants_buffer;
	RID spd_buffer;
	RID rcas_buffer;

	LocalVector<RID> owned;

	~FSR3Context();
};

class FSR3Effect {
public:
	struct Parameters {
		FSR3Context *context = nullptr;
		RID color;
		RID depth;
		RID velocity;
		RID reactive;
		RID exposure;
		RID output;
		float z_near = 0.0f;
		float z_far = 0.0f;
		float fovy = 0.0f;
		Vector2 jitter;
		float delta_time = 0.0f;
		float sharpness = 0.0f;
		bool reset_accumulation = false;
		Projection reprojection;
	};

	FSR3Effect();
	~FSR3Effect();
	FSR3Context *create_context(Size2i p_internal_size, Size2i p_target_size);
	void upscale(const Parameters &p_params);

private:
	enum PassID {
		PASS_PREPARE_INPUTS,
		PASS_LUMA_PYRAMID,
		PASS_SHADING_CHANGE_PYRAMID,
		PASS_SHADING_CHANGE,
		PASS_PREPARE_REACTIVITY,
		PASS_LUMA_INSTABILITY,
		PASS_ACCUMULATE,
		PASS_ACCUMULATE_SHARPEN,
		PASS_RCAS,
		PASS_MAX,
	};

	struct Pass {
		ShaderRD *shader = nullptr;
		RID shader_version; // Null where another pass owns it.
		RID shader_rid;
		RID pipeline;
	};

	struct {
		Fsr3PrepareInputsPassShaderRD prepare_inputs;
		Fsr3LumaPyramidPassShaderRD luma_pyramid;
		Fsr3ShadingChangePyramidPassShaderRD shading_change_pyramid;
		Fsr3ShadingChangePassShaderRD shading_change;
		Fsr3PrepareReactivityPassShaderRD prepare_reactivity;
		Fsr3LumaInstabilityPassShaderRD luma_instability;
		Fsr3AccumulatePassShaderRD accumulate;
		Fsr3RcasPassShaderRD rcas;
	} shaders;

	Pass passes[PASS_MAX];
	RID point_clamp_sampler;
	RID linear_clamp_sampler;

	RID default_exposure;
	RID default_reactivity;
	RID lanczos_lut;

	void _create_pass(PassID p_id, ShaderRD *p_shader, const Vector<String> &p_modes, const String &p_defines, uint32_t p_variant);
	RID _create_texture(FSR3Context *p_context, RD::DataFormat p_format, Size2i p_size, uint32_t p_mipmaps = 1);
	// Binds the textures read, then those written, then the buffers, in order from binding 0.
	void _dispatch(PassID p_id, std::initializer_list<RID> p_sampled, std::initializer_list<RID> p_storage, std::initializer_list<RID> p_buffers, Size2i p_groups);
};

} // namespace RendererRD
