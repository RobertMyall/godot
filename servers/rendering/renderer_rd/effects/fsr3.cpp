/**************************************************************************/
/*  fsr3.cpp                                                              */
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

#include "fsr3.h"

#include "core/math/math_funcs.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

using namespace RendererRD;

static constexpr uint32_t FSR3_SPD_LEVELS = 6;

static float lanczos2(float p_value) {
	return Math::abs(p_value) < CMP_EPSILON ? 1.0f : (Math::sin(Math::PI * p_value) / (Math::PI * p_value)) * (Math::sin(0.5f * Math::PI * p_value) / (0.5f * Math::PI * p_value));
}

static Size2i groups_of(Size2i p_size, int p_group) {
	return Size2i((p_size.x + p_group - 1) / p_group, (p_size.y + p_group - 1) / p_group);
}

FSR3Context::~FSR3Context() {
	RenderingDevice *rd = RD::get_singleton();
	// Slices were made after their texture, and go before it.
	for (int64_t i = int64_t(owned.size()) - 1; i >= 0; i--) {
		rd->free_rid(owned[i]);
	}
}

void FSR3Effect::_create_pass(PassID p_id, ShaderRD *p_shader, const Vector<String> &p_modes, const String &p_defines, uint32_t p_variant) {
	Pass &pass = passes[p_id];
	pass.shader = p_shader;
	pass.shader->initialize(p_modes, p_defines);
	pass.shader_version = pass.shader->version_create();
	pass.shader_rid = pass.shader->version_get_shader(pass.shader_version, p_variant);
	ERR_FAIL_COND(pass.shader_rid.is_null());
	pass.pipeline = RD::get_singleton()->compute_pipeline_create(pass.shader_rid);
	ERR_FAIL_COND(pass.pipeline.is_null());
}

FSR3Effect::FSR3Effect() {
	RenderingDevice *rd = RD::get_singleton();

	// AMD's shader permutation for a low resolution, unjittered velocity buffer and inverted depth.
	const String defines =
			"\n#define FFX_GPU 1\n"
			"\n#define FFX_GLSL 1\n"
			"\n#define FFX_FSR3UPSCALER_OPTION_UPSAMPLE_SAMPLERS_USE_DATA_HALF 0\n"
			"\n#define FFX_FSR3UPSCALER_OPTION_ACCUMULATE_SAMPLERS_USE_DATA_HALF 0\n"
			"\n#define FFX_FSR3UPSCALER_OPTION_REPROJECT_SAMPLERS_USE_DATA_HALF 1\n"
			"\n#define FFX_FSR3UPSCALER_OPTION_POSTPROCESSLOCKSTATUS_SAMPLERS_USE_DATA_HALF 0\n"
			"\n#define FFX_FSR3UPSCALER_OPTION_UPSAMPLE_USE_LANCZOS_TYPE 2\n"
			"\n#define FFX_FSR3UPSCALER_OPTION_REPROJECT_USE_LANCZOS_TYPE 0\n"
			"\n#define FFX_FSR3UPSCALER_OPTION_HDR_COLOR_INPUT 1\n"
			"\n#define FFX_FSR3UPSCALER_OPTION_LOW_RESOLUTION_MOTION_VECTORS 1\n"
			"\n#define FFX_FSR3UPSCALER_OPTION_JITTERED_MOTION_VECTORS 0\n"
			"\n#define FFX_FSR3UPSCALER_OPTION_INVERTED_DEPTH 1\n"
			"\n#define FFX_FSR3UPSCALER_OPTION_GODOT_REACTIVE_MASK_CLAMP 1\n"
			"\n#define FFX_FSR3UPSCALER_OPTION_GODOT_DERIVE_INVALID_MOTION_VECTORS 1\n";

	Vector<String> modes_single;
	modes_single.push_back("\n#define FFX_HALF 0\n");

	Vector<String> modes;
	modes.push_back("\n#define FFX_HALF 0\n");
	modes.push_back("\n#define FFX_HALF 1\n");

	Vector<String> accumulate_modes;
	accumulate_modes.push_back("\n#define FFX_HALF 0\n#define FFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING 0\n");
	accumulate_modes.push_back("\n#define FFX_HALF 0\n#define FFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING 1\n");
	accumulate_modes.push_back("\n#define FFX_HALF 1\n#define FFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING 0\n");
	accumulate_modes.push_back("\n#define FFX_HALF 1\n#define FFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING 1\n");

	const bool half = rd->has_feature(RD::Features::SUPPORTS_HALF_FLOAT);
	const uint32_t variant = half ? 1 : 0;
	// AMD's own rule: the accumulate pass is slower with half floats on NVIDIA.
	const uint32_t accumulate_variant = half && rd->get_device_vendor_name() != "NVIDIA" ? 2 : 0;

	_create_pass(PASS_PREPARE_INPUTS, &shaders.prepare_inputs, modes, defines, variant);
	_create_pass(PASS_LUMA_PYRAMID, &shaders.luma_pyramid, modes, defines, variant);
	_create_pass(PASS_SHADING_CHANGE_PYRAMID, &shaders.shading_change_pyramid, modes, defines, variant);
	_create_pass(PASS_SHADING_CHANGE, &shaders.shading_change, modes, defines, variant);
	_create_pass(PASS_PREPARE_REACTIVITY, &shaders.prepare_reactivity, modes, defines, variant);
	_create_pass(PASS_LUMA_INSTABILITY, &shaders.luma_instability, modes, defines, variant);
	_create_pass(PASS_ACCUMULATE, &shaders.accumulate, accumulate_modes, defines, accumulate_variant);
	_create_pass(PASS_RCAS, &shaders.rcas, modes_single, defines, 0);

	{
		// The same shader, in its version that leaves the output to the sharpening pass.
		Pass &sharpen = passes[PASS_ACCUMULATE_SHARPEN];
		sharpen.shader = &shaders.accumulate;
		sharpen.shader_rid = sharpen.shader->version_get_shader(passes[PASS_ACCUMULATE].shader_version, accumulate_variant + 1);
		sharpen.pipeline = rd->compute_pipeline_create(sharpen.shader_rid);
	}

	RD::SamplerState state;
	state.mag_filter = RD::SAMPLER_FILTER_NEAREST;
	state.min_filter = RD::SAMPLER_FILTER_NEAREST;
	state.repeat_u = RD::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE;
	state.repeat_v = RD::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE;
	state.repeat_w = RD::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE;
	state.min_lod = -1000.0f;
	state.max_lod = 1000.0f;
	state.anisotropy_max = 1.0;
	point_clamp_sampler = rd->sampler_create(state);

	state.mag_filter = RD::SAMPLER_FILTER_LINEAR;
	state.min_filter = RD::SAMPLER_FILTER_LINEAR;
	linear_clamp_sampler = rd->sampler_create(state);

	RD::TextureFormat format;
	format.texture_type = RD::TEXTURE_TYPE_2D;
	format.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_CAN_UPDATE_BIT;
	format.width = 1;
	format.height = 1;
	Vector<Vector<uint8_t>> data;
	data.resize(1);

	format.format = RD::DATA_FORMAT_R32G32_SFLOAT;
	data.write[0].resize_initialized(8);
	default_exposure = rd->texture_create(format, RD::TextureView(), data);

	format.format = RD::DATA_FORMAT_R8_UNORM;
	data.write[0].clear();
	data.write[0].resize_initialized(1);
	default_reactivity = rd->texture_create(format, RD::TextureView(), data);

	format.format = RD::DATA_FORMAT_R16_SNORM;
	format.width = 128;
	data.write[0].resize_initialized(128 * sizeof(int16_t));
	int16_t *lut = reinterpret_cast<int16_t *>(data.write[0].ptrw());
	for (int i = 0; i < 128; i++) {
		lut[i] = int16_t(Math::round(lanczos2(2.0f * i / 127.0f) * 32767.0f));
	}
	lanczos_lut = rd->texture_create(format, RD::TextureView(), data);
}

FSR3Effect::~FSR3Effect() {
	RenderingDevice *rd = RD::get_singleton();
	rd->free_rid(point_clamp_sampler);
	rd->free_rid(linear_clamp_sampler);
	rd->free_rid(default_exposure);
	rd->free_rid(default_reactivity);
	rd->free_rid(lanczos_lut);

	for (Pass &pass : passes) {
		// The pipelines go with their shaders.
		if (pass.shader_version.is_valid()) {
			pass.shader->version_free(pass.shader_version);
		}
	}
}

RID FSR3Effect::_create_texture(FSR3Context *p_context, RD::DataFormat p_format, Size2i p_size, uint32_t p_mipmaps) {
	RD::TextureFormat format;
	format.texture_type = RD::TEXTURE_TYPE_2D;
	format.format = p_format;
	format.width = MAX(p_size.x, 1);
	format.height = MAX(p_size.y, 1);
	format.mipmaps = p_mipmaps;
	format.usage_bits = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
	RID texture = RD::get_singleton()->texture_create(format, RD::TextureView());
	p_context->owned.push_back(texture);
	return texture;
}

FSR3Context *FSR3Effect::create_context(Size2i p_internal_size, Size2i p_target_size) {
	RenderingDevice *rd = RD::get_singleton();
	FSR3Context *context = memnew(FSR3Context);
	context->render_size = p_internal_size;
	context->upscale_size = p_target_size;
	const Size2i half_size = Size2i(MAX(p_internal_size.x / 2, 1), MAX(p_internal_size.y / 2, 1));

	for (int i = 0; i < 2; i++) {
		context->accumulation[i] = _create_texture(context, RD::DATA_FORMAT_R8_UNORM, p_internal_size);
		context->luma[i] = _create_texture(context, RD::DATA_FORMAT_R16_SFLOAT, p_internal_size);
		context->luma_history[i] = _create_texture(context, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, p_internal_size);
		context->upscaled[i] = _create_texture(context, RD::DATA_FORMAT_R16G16B16A16_SFLOAT, p_target_size);
	}

	context->intermediate = _create_texture(context, RD::DATA_FORMAT_R16_SFLOAT, p_internal_size);
	context->dilated_reactive_masks = _create_texture(context, RD::DATA_FORMAT_R8G8B8A8_UNORM, p_internal_size);
	context->dilated_motion_vectors = _create_texture(context, RD::DATA_FORMAT_R16G16_SFLOAT, p_internal_size);
	context->dilated_depth = _create_texture(context, RD::DATA_FORMAT_R32_SFLOAT, p_internal_size);
	context->previous_nearest_depth = _create_texture(context, RD::DATA_FORMAT_R32_UINT, p_internal_size);
	context->shading_change = _create_texture(context, RD::DATA_FORMAT_R8_UNORM, half_size);
	context->farthest_depth_mip1 = _create_texture(context, RD::DATA_FORMAT_R16_SFLOAT, half_size);
	context->new_locks = _create_texture(context, RD::DATA_FORMAT_R8_UNORM, p_target_size);
	context->spd_atomic = _create_texture(context, RD::DATA_FORMAT_R32_UINT, Size2i(1, 1));
	context->frame_info = _create_texture(context, RD::DATA_FORMAT_R32G32B32A32_SFLOAT, Size2i(1, 1));

	uint32_t mipmaps = 1;
	while ((MAX(half_size.x, half_size.y) >> mipmaps) > 0) {
		mipmaps++;
	}
	context->spd_mips = _create_texture(context, RD::DATA_FORMAT_R16G16_SFLOAT, half_size, mipmaps);
	for (uint32_t i = 0; i < MIN(mipmaps, FSR3_SPD_LEVELS); i++) {
		RID slice = rd->texture_create_shared_from_slice(RD::TextureView(), context->spd_mips, 0, i);
		context->spd_mip_slices.push_back(slice);
		context->owned.push_back(slice);
	}

	context->constants_buffer = rd->uniform_buffer_create(sizeof(FSR3Context::Constants));
	context->spd_buffer = rd->uniform_buffer_create(32);
	context->rcas_buffer = rd->uniform_buffer_create(16);
	context->owned.push_back(context->constants_buffer);
	context->owned.push_back(context->spd_buffer);
	context->owned.push_back(context->rcas_buffer);

	return context;
}

void FSR3Effect::_dispatch(PassID p_id, std::initializer_list<RID> p_sampled, std::initializer_list<RID> p_storage, std::initializer_list<RID> p_buffers, Size2i p_groups) {
	UniformSetCacheRD *uniform_set_cache = UniformSetCacheRD::get_singleton();
	ERR_FAIL_NULL(uniform_set_cache);
	RenderingDevice *rd = RD::get_singleton();
	const Pass &pass = passes[p_id];

	thread_local LocalVector<RD::Uniform> uniforms;
	uniforms.clear();
	int binding = 0;
	for (const RID &rid : p_sampled) {
		uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_TEXTURE, binding++, rid));
	}
	for (const RID &rid : p_storage) {
		uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_IMAGE, binding++, rid));
	}
	for (const RID &rid : p_buffers) {
		uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_UNIFORM_BUFFER, binding++, rid));
	}

	RD::Uniform u_point(RD::UNIFORM_TYPE_SAMPLER, 0, point_clamp_sampler);
	RD::Uniform u_linear(RD::UNIFORM_TYPE_SAMPLER, 1, linear_clamp_sampler);

	RD::ComputeListID compute_list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(compute_list, pass.pipeline);
	rd->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache_vec(pass.shader_rid, 0, uniforms), 0);
	rd->compute_list_bind_uniform_set(compute_list, uniform_set_cache->get_cache(pass.shader_rid, 1, u_point, u_linear), 1);
	rd->compute_list_dispatch(compute_list, p_groups.x, p_groups.y, 1);
	rd->compute_list_end();
}

void FSR3Effect::upscale(const Parameters &p_params) {
	FSR3Context &ctx = *p_params.context;
	RenderingDevice *rd = RD::get_singleton();

	const bool reset = p_params.reset_accumulation || ctx.first_frame;
	const uint32_t current = ctx.resource_frame & 1;
	const uint32_t previous = current ^ 1;
	const Size2i render = ctx.render_size;
	const Size2i target = ctx.upscale_size;

	// Constants.
	FSR3Context::Constants &c = ctx.constants;
	const float aspect = float(render.x) / float(render.y);
	const float tan_half_fovy = Math::tan(p_params.fovy * 0.5f);
	const int phase_count = int(8.0f * Math::pow(float(target.x) / float(render.x), 2.0f));

	c.previous_jitter[0] = ctx.first_frame ? p_params.jitter.x : c.jitter[0];
	c.previous_jitter[1] = ctx.first_frame ? p_params.jitter.y : c.jitter[1];
	c.jitter[0] = p_params.jitter.x;
	c.jitter[1] = p_params.jitter.y;

	for (int i = 0; i < 2; i++) {
		c.previous_render_size[i] = ctx.first_frame ? render[i] : c.render_size[i];
		c.previous_upscale_size[i] = ctx.first_frame ? target[i] : c.upscale_size[i];
		c.render_size[i] = render[i];
		c.upscale_size[i] = target[i];
		c.max_render_size[i] = render[i];
		c.max_upscale_size[i] = target[i];
		c.motion_vector_scale[i] = 1.0f; // The velocity buffer holds UVs.
		c.downscale_factor[i] = float(render[i]) / float(target[i]);
	}

	{
		// Depth is inverted, so the far plane takes the near one's part.
		const float f_min = MAX(p_params.z_near, p_params.z_far);
		const float f_max = MIN(p_params.z_near, p_params.z_far);
		const float q = f_max / (f_min - f_max);
		c.device_to_view_depth[0] = -q;
		c.device_to_view_depth[1] = q * f_min;
		c.device_to_view_depth[2] = aspect * tan_half_fovy;
		c.device_to_view_depth[3] = tan_half_fovy;
	}

	c.tan_half_fov = tan_half_fovy * aspect;
	c.delta_time = CLAMP(p_params.delta_time, 0.0f, 1.0f);
	if (ctx.first_frame || c.jitter_phase_count == 0.0f) {
		c.jitter_phase_count = float(phase_count);
	} else if (c.jitter_phase_count != float(phase_count)) {
		c.jitter_phase_count += phase_count > int(c.jitter_phase_count) ? 1.0f : -1.0f;
	}
	c.frame_index = reset ? 0.0f : c.frame_index + 1.0f;
	MaterialStorage::store_camera(p_params.reprojection, c.reprojection_matrix);
	rd->buffer_update(ctx.constants_buffer, 0, sizeof(c), &c);

	const Size2i spd_groups = groups_of(render, 64);
	const uint32_t spd_constants[8] = {
		uint32_t(MIN(Math::floor(Math::log2(float(MAX(render.x, render.y)))), 12.0f)),
		uint32_t(spd_groups.x * spd_groups.y),
		0, 0,
		uint32_t(render.x), uint32_t(render.y),
		0, 0
	};
	rd->buffer_update(ctx.spd_buffer, 0, sizeof(spd_constants), spd_constants);

	// Clears.
	const Color zero = Color(0, 0, 0, 0);
	if (ctx.first_frame) {
		for (int i = 0; i < 2; i++) {
			rd->texture_clear(ctx.accumulation[i], zero, 0, 1, 0, 1);
			rd->texture_clear(ctx.luma[i], zero, 0, 1, 0, 1);
			rd->texture_clear(ctx.luma_history[i], zero, 0, 1, 0, 1);
			rd->texture_clear(ctx.upscaled[i], zero, 0, 1, 0, 1);
		}
		rd->texture_clear(ctx.new_locks, zero, 0, 1, 0, 1);
	}
	if (reset) {
		rd->texture_clear(ctx.accumulation[previous], zero, 0, 1, 0, 1);
		rd->texture_clear(ctx.frame_info, Color(-1, 1, 0, 0), 0, 1, 0, 1);
	}
	rd->texture_clear(ctx.previous_nearest_depth, zero, 0, 1, 0, 1);
	rd->texture_clear(ctx.spd_atomic, zero, 0, 1, 0, 1);
	rd->texture_clear(ctx.spd_mips, zero, 0, rd->texture_get_format(ctx.spd_mips).mipmaps, 0, 1);

	const RID exposure = p_params.exposure.is_valid() ? p_params.exposure : default_exposure;
	const RID reactive = p_params.reactive.is_valid() ? p_params.reactive : default_reactivity;
	RID mips[FSR3_SPD_LEVELS];
	for (uint32_t i = 0; i < FSR3_SPD_LEVELS; i++) {
		mips[i] = ctx.spd_mip_slices[MIN(i, ctx.spd_mip_slices.size() - 1)];
	}

	const Size2i render_groups = groups_of(render, 8);
	const Size2i target_groups = groups_of(target, 8);

	_dispatch(PASS_PREPARE_INPUTS,
			{ p_params.velocity, p_params.depth, p_params.color },
			{ ctx.dilated_motion_vectors, ctx.dilated_depth, ctx.previous_nearest_depth, ctx.intermediate, ctx.luma[current] },
			{ ctx.constants_buffer }, render_groups);

	_dispatch(PASS_LUMA_PYRAMID,
			{ ctx.luma[current], ctx.intermediate },
			{ ctx.spd_atomic, ctx.frame_info, mips[0], mips[1], mips[2], mips[3], mips[4], mips[5], ctx.farthest_depth_mip1 },
			{ ctx.constants_buffer, ctx.spd_buffer }, spd_groups);

	_dispatch(PASS_SHADING_CHANGE_PYRAMID,
			{ ctx.luma[current], ctx.luma[previous], ctx.dilated_motion_vectors, exposure },
			{ ctx.spd_atomic, mips[0], mips[1], mips[2], mips[3], mips[4], mips[5] },
			{ ctx.constants_buffer, ctx.spd_buffer }, spd_groups);

	_dispatch(PASS_SHADING_CHANGE,
			{ ctx.spd_mips },
			{ ctx.shading_change },
			{ ctx.constants_buffer }, groups_of(Size2i(render.x / 2, render.y / 2), 8).maxi(1));

	_dispatch(PASS_PREPARE_REACTIVITY,
			{ ctx.previous_nearest_depth, ctx.dilated_motion_vectors, ctx.dilated_depth, reactive, default_reactivity, ctx.accumulation[previous], ctx.shading_change, ctx.luma[current], exposure },
			{ ctx.dilated_reactive_masks, ctx.new_locks, ctx.accumulation[current] },
			{ ctx.constants_buffer }, render_groups);

	_dispatch(PASS_LUMA_INSTABILITY,
			{ exposure, ctx.dilated_reactive_masks, ctx.dilated_motion_vectors, ctx.frame_info, ctx.luma_history[previous], ctx.farthest_depth_mip1, ctx.luma[current] },
			{ ctx.luma_history[current], ctx.intermediate },
			{ ctx.constants_buffer }, render_groups);

	const bool sharpen = p_params.sharpness > 1e-6f;
	_dispatch(sharpen ? PASS_ACCUMULATE_SHARPEN : PASS_ACCUMULATE,
			{ exposure, ctx.dilated_reactive_masks, ctx.dilated_motion_vectors, ctx.upscaled[previous], lanczos_lut, ctx.farthest_depth_mip1, ctx.luma[current], ctx.intermediate, p_params.color },
			{ ctx.upscaled[current], p_params.output, ctx.new_locks },
			{ ctx.constants_buffer }, target_groups);

	if (sharpen) {
		// FsrRcasCon: the sharpness in stops, then as a factor, as a float and as two half floats.
		const float stops = -2.0f * CLAMP(p_params.sharpness, 0.0f, 1.0f) + 2.0f;
		const float factor = Math::pow(2.0f, -stops);
		const uint32_t factor_half = Math::make_half_float(factor);
		uint32_t rcas_constants[4] = { 0, factor_half | (factor_half << 16), 0, 0 };
		memcpy(rcas_constants, &factor, sizeof(float));
		rd->buffer_update(ctx.rcas_buffer, 0, sizeof(rcas_constants), rcas_constants);

		_dispatch(PASS_RCAS,
				{ exposure, ctx.upscaled[current] },
				{ p_params.output },
				{ ctx.constants_buffer, ctx.rcas_buffer }, groups_of(target, 16));
	}

	ctx.first_frame = false;
	ctx.resource_frame++;
}
