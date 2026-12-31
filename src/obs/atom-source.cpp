/*
Atom - Particle system plugin for OBS Studio
Copyright (C) 2026 Voidscape Development

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

#include "atom-source.hpp"
#include "atom-audio-meter.hpp"
#include "atom-properties.hpp"
#include "atom-renderer.hpp"
#include "atom-serialize.hpp"
#include "atom-core/atom-modulation.hpp"
#include "atom-core/atom-system.hpp"
#include "plugin-support.h"

#include <graphics/matrix4.h>
#include <graphics/vec3.h>
#include <obs.hpp>

#include <cstring>
#include <mutex>
#include <vector>

namespace atom {

namespace {

struct EmitterSource {
	obs_source_t *source = nullptr;
	AtomSystem system;
	AtomRenderer renderer;
	ModulationEngine modulation;
	AudioMeter audio;

	/// Configuration as saved. Modulation is applied on top of it, straight into the system's
	/// live configuration.
	EmitterConfig base;
	/// `base.scene.sources` split into names once per configuration instead of once per frame.
	std::vector<std::string> trackedNames;

	/// Atom Filter: the emitter fits the filtered source and draws around / on top of it.
	bool filter = false;
	/// Filter only: extra pixels on every side of the source the atoms may draw into.
	float margin = 0.0f;

	/// Bursts requested by a hotkey, the proc handler or obs-websocket since the last tick.
	int pendingBursts = 0;
	double time = 0.0;
	/// Where on the endpoint source atoms head for; a "random" anchor is picked once per emitter
	/// rather than once per frame, so the target holds still.
	Vec2 anchor{0.5f, 0.5f};

	obs_hotkey_id burstHotkey = OBS_INVALID_HOTKEY_ID;
	obs_hotkey_id resetHotkey = OBS_INVALID_HOTKEY_ID;
	obs_hotkey_id toggleHotkey = OBS_INVALID_HOTKEY_ID;

	/// Guards everything above between the UI, audio and video threads.
	std::mutex mutex;

	/// Video thread only. The scene the emitter was last found in, and the seconds left before
	/// the next look for a better one or for an audio source that was missing.
	obs_weak_source_t *scene = nullptr;
	float sceneSearch = 0.0f;
	float audioRetry = 0.0f;
};

/// Base size of the source an Atom Filter is applied to, or false when there is none yet.
bool filterTargetSize(obs_source_t *filter, uint32_t &width, uint32_t &height)
{
	obs_source_t *target = obs_filter_get_target(filter);
	width = target ? obs_source_get_base_width(target) : 0;
	height = target ? obs_source_get_base_height(target) : 0;
	return width > 0 && height > 0;
}

/// A filter's emitter always covers its source exactly; the stored width/height are ignored.
void fitToTarget(obs_source_t *source, EmitterConfig &config)
{
	uint32_t width = 0, height = 0;
	if (obs_source_get_type(source) == OBS_SOURCE_TYPE_FILTER && filterTargetSize(source, width, height)) {
		config.emission.width = width;
		config.emission.height = height;
	}
}

std::vector<std::string> splitNames(const std::string &list)
{
	std::vector<std::string> names;
	size_t start = 0;
	while (start <= list.size()) {
		const size_t end = list.find(',', start);
		std::string name = list.substr(start, end == std::string::npos ? std::string::npos : end - start);

		const size_t first = name.find_first_not_of(" \t");
		const size_t last = name.find_last_not_of(" \t");
		if (first != std::string::npos)
			names.push_back(name.substr(first, last - first + 1));

		if (end == std::string::npos)
			break;
		start = end + 1;
	}
	return names;
}

/// Point inside a scene item's bounding box for a given anchor id, in unit coordinates.
Vec2 anchorPoint(const std::string &anchorId, Random &random)
{
	if (anchorId == "top_left")
		return {0.0f, 0.0f};
	if (anchorId == "top_right")
		return {1.0f, 0.0f};
	if (anchorId == "bottom_left")
		return {0.0f, 1.0f};
	if (anchorId == "bottom_right")
		return {1.0f, 1.0f};
	if (anchorId == "random")
		return {random.next(), random.next()};
	return {0.5f, 0.5f};
}

/// Maps a point on another item's unit square into the emitter's own normalized space.
Vec2 mapIntoEmitter(const matrix4 &targetBox, const matrix4 &emitterInverse, const Vec2 &unitPoint)
{
	vec3 point;
	vec3_set(&point, unitPoint.x, unitPoint.y, 0.0f);
	vec3_transform(&point, &point, &targetBox);
	vec3_transform(&point, &point, &emitterInverse);
	return {point.x, point.y};
}

/// What one pass over a scene's items collects for the emitter: where the emitter itself sits, and
/// the boxes of the items it heads for or collides with, all in scene coordinates.
struct SceneWalk {
	obs_source_t *self = nullptr;
	/// Endpoint source, or nullptr for none.
	const char *targetName = nullptr;
	bool wantObjects = false;
	bool trackAll = false;
	std::vector<std::string> names;

	bool foundSelf = false;
	bool foundTarget = false;
	matrix4 selfBox;
	matrix4 targetBox;
	std::vector<matrix4> boxes;
};

/// Items are matched by identity and walked once. `parent` is the transform of the group being
/// walked, since items in a group are positioned relative to it.
void collectItems(obs_scene_t *scene, const matrix4 *parent, SceneWalk &walk)
{
	struct Context {
		const matrix4 *parent;
		SceneWalk *walk;
	} context{parent, &walk};

	obs_scene_enum_items(
		scene,
		[](obs_scene_t *, obs_sceneitem_t *item, void *param) {
			const Context *ctx = static_cast<Context *>(param);
			SceneWalk &walk = *ctx->walk;
			obs_source_t *source = obs_sceneitem_get_source(item);
			const char *name = obs_source_get_name(source);
			const bool group = obs_sceneitem_is_group(item);

			matrix4 box;
			obs_sceneitem_get_box_transform(item, &box);
			if (ctx->parent)
				matrix4_mul(&box, &box, ctx->parent);

			if (source == walk.self) {
				walk.selfBox = box;
				walk.foundSelf = true;
				return true;
			}
			if (!name)
				return true;
			if (walk.targetName && !walk.foundTarget && strcmp(name, walk.targetName) == 0) {
				walk.targetBox = box;
				walk.foundTarget = true;
			}
			if (!obs_sceneitem_visible(item))
				return true;

			bool tracked = walk.trackAll && !group;
			for (size_t i = 0; walk.wantObjects && !tracked && i < walk.names.size(); ++i)
				tracked = walk.names[i] == name;
			if (walk.wantObjects && tracked)
				walk.boxes.push_back(box);

			if (group) {
				matrix4 transform;
				obs_sceneitem_get_draw_transform(item, &transform);
				collectItems(obs_sceneitem_group_get_scene(item), &transform, walk);
			}
			return true;
		},
		&context);
}

/// Walks the scene the emitter is in. An emitter used in several scenes follows the one on
/// screen; the choice is kept and only looked for again, twice a second at most, once that scene
/// is no longer showing or no longer holds the emitter.
void resolveScene(EmitterSource *emitter, SceneWalk &walk, float seconds)
{
	OBSSourceAutoRelease scene = obs_weak_source_get_source(emitter->scene);
	if (scene)
		collectItems(obs_scene_from_source(scene), nullptr, walk);

	emitter->sceneSearch -= seconds;
	if ((walk.foundSelf && obs_source_showing(scene)) || emitter->sceneSearch > 0.0f)
		return;
	emitter->sceneSearch = 0.5f;

	struct Search {
		obs_source_t *self;
		obs_weak_source_t *best;
	} search{emitter->source, nullptr};

	obs_enum_scenes(
		[](void *param, obs_source_t *candidate) {
			Search *ctx = static_cast<Search *>(param);
			SceneWalk probe;
			probe.self = ctx->self;
			collectItems(obs_scene_from_source(candidate), nullptr, probe);
			if (!probe.foundSelf || (ctx->best && !obs_source_showing(candidate)))
				return true;

			obs_weak_source_release(ctx->best);
			ctx->best = obs_source_get_weak_source(candidate);
			return !obs_source_showing(candidate);
		},
		&search);

	OBSSourceAutoRelease found = obs_weak_source_get_source(search.best);
	if (found && found.Get() != scene.Get()) {
		walk.foundSelf = walk.foundTarget = false;
		walk.boxes.clear();
		collectItems(obs_scene_from_source(found), nullptr, walk);
	}
	if (found) {
		obs_weak_source_release(emitter->scene);
		emitter->scene = search.best;
	} else {
		obs_weak_source_release(search.best);
	}
}

/// Builds an emitter-local rectangle from a scene item's box transform.
SceneObject objectFromBox(const matrix4 &box, const matrix4 &emitterInverse, const Vec2 &scale, float padding)
{
	const auto corner = [&](float x, float y) {
		const Vec2 point = mapIntoEmitter(box, emitterInverse, {x, y});
		return Vec2{point.x * scale.x, point.y * scale.y};
	};
	const Vec2 topLeft = corner(0.0f, 0.0f);
	const Vec2 topRight = corner(1.0f, 0.0f);
	const Vec2 bottomLeft = corner(0.0f, 1.0f);
	const Vec2 edge = topRight - topLeft;

	SceneObject object;
	object.center = (topLeft + topRight + corner(1.0f, 1.0f) + bottomLeft) * 0.25f;
	object.halfSize = {std::max(1.0f, edge.length() * 0.5f + padding),
			   std::max(1.0f, (bottomLeft - topLeft).length() * 0.5f + padding)};
	object.rotation = rad2deg(std::atan2(edge.y, edge.x));
	return object;
}

// ---------------------------------------------------------------------------------------------
// Triggers
// ---------------------------------------------------------------------------------------------

void queueBurst(EmitterSource *emitter, int count)
{
	std::lock_guard<std::mutex> lock(emitter->mutex);
	emitter->pendingBursts += count > 0 ? count : std::max(1, emitter->base.emission.burstCount);
}

/// Kept in the settings as well, so an emitter that was stopped is still stopped after a restart.
/// Written straight into them, without an update: nothing about the configuration changed.
void setEmitting(EmitterSource *emitter, bool enabled)
{
	{
		std::lock_guard<std::mutex> lock(emitter->mutex);
		emitter->system.setEmitting(enabled);
	}
	OBSDataAutoRelease settings = obs_source_get_settings(emitter->source);
	obs_data_set_bool(settings, "emitting", enabled);
}

void onBurstHotkey(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	(void)id;
	(void)hotkey;
	if (pressed)
		queueBurst(static_cast<EmitterSource *>(data), 0);
}

void onResetHotkey(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	(void)id;
	(void)hotkey;
	if (!pressed)
		return;

	EmitterSource *emitter = static_cast<EmitterSource *>(data);
	std::lock_guard<std::mutex> lock(emitter->mutex);
	emitter->system.reset();
}

void onToggleHotkey(void *data, obs_hotkey_id id, obs_hotkey_t *hotkey, bool pressed)
{
	(void)id;
	(void)hotkey;
	if (!pressed)
		return;

	EmitterSource *emitter = static_cast<EmitterSource *>(data);
	setEmitting(emitter, !emitter->system.emitting());
}

void procBurst(void *data, calldata_t *cd)
{
	EmitterSource *emitter = static_cast<EmitterSource *>(data);
	long long count = 0;
	calldata_get_int(cd, "count", &count);
	queueBurst(emitter, static_cast<int>(count));
}

void procReset(void *data, calldata_t *cd)
{
	(void)cd;
	EmitterSource *emitter = static_cast<EmitterSource *>(data);
	std::lock_guard<std::mutex> lock(emitter->mutex);
	emitter->system.reset();
}

void procSetEmitting(void *data, calldata_t *cd)
{
	EmitterSource *emitter = static_cast<EmitterSource *>(data);
	bool enabled = true;
	calldata_get_bool(cd, "enabled", &enabled);
	setEmitting(emitter, enabled);
}

void procGetStatus(void *data, calldata_t *cd)
{
	EmitterSource *emitter = static_cast<EmitterSource *>(data);
	std::lock_guard<std::mutex> lock(emitter->mutex);
	calldata_set_int(cd, "atoms", static_cast<long long>(emitter->system.count()));
	calldata_set_bool(cd, "emitting", emitter->system.emitting());
}

void registerTriggers(EmitterSource *emitter, obs_source_t *source)
{
	emitter->burstHotkey = obs_hotkey_register_source(source, "atom.burst", obs_module_text("Atom.Hotkey.Burst"),
							  onBurstHotkey, emitter);
	emitter->resetHotkey = obs_hotkey_register_source(source, "atom.reset", obs_module_text("Atom.Hotkey.Reset"),
							  onResetHotkey, emitter);
	emitter->toggleHotkey = obs_hotkey_register_source(source, "atom.toggle", obs_module_text("Atom.Hotkey.Toggle"),
							   onToggleHotkey, emitter);

	// Procedures let scripts and other plugins drive the emitter; obs-websocket clients go
	// through the vendor requests in atom-triggers.cpp, which call the same code.
	proc_handler_t *handler = obs_source_get_proc_handler(source);
	proc_handler_add(handler, "void burst(in int count)", procBurst, emitter);
	proc_handler_add(handler, "void reset()", procReset, emitter);
	proc_handler_add(handler, "void set_emitting(in bool enabled)", procSetEmitting, emitter);
	proc_handler_add(handler, "void get_status(out int atoms, out bool emitting)", procGetStatus, emitter);
}

void unregisterTriggers(EmitterSource *emitter)
{
	for (obs_hotkey_id id : {emitter->burstHotkey, emitter->resetHotkey, emitter->toggleHotkey}) {
		if (id != OBS_INVALID_HOTKEY_ID)
			obs_hotkey_unregister(id);
	}
	emitter->burstHotkey = OBS_INVALID_HOTKEY_ID;
	emitter->resetHotkey = OBS_INVALID_HOTKEY_ID;
	emitter->toggleHotkey = OBS_INVALID_HOTKEY_ID;
}

// ---------------------------------------------------------------------------------------------
// Source callbacks
// ---------------------------------------------------------------------------------------------

const char *emitterGetName(void *)
{
	return obs_module_text("Atom.Emitter");
}

void applyConfiguration(EmitterSource *emitter, const EmitterConfig &config)
{
	emitter->base = config;
	fitToTarget(emitter->source, emitter->base);
	emitter->trackedNames = splitNames(config.scene.sources);
	// Seeded by the emitter itself, so the point survives edits but differs between emitters.
	Random random(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(emitter) >> 4));
	emitter->anchor = anchorPoint(config.physics.endpoint.anchorId, random);
	emitter->modulation.setRoutes(config.modulation);
	emitter->audio.setEnvelope(config.audio.attack, config.audio.release, config.audio.gain);
	emitter->audio.attach(config.audio.sourceName);
	emitter->system.configure(emitter->base);
	emitter->renderer.invalidate();
}

/// Settings name other sources, so a rename has to be followed or the link is lost on the next
/// load. The keys are the audio, endpoint and tracked-source fields of atom-config.cpp.
void onSourceRename(void *data, calldata_t *cd)
{
	EmitterSource *emitter = static_cast<EmitterSource *>(data);
	const std::string previous = calldata_string(cd, "prev_name");
	const char *renamed = calldata_string(cd, "new_name");

	OBSDataAutoRelease settings = obs_source_get_settings(emitter->source);
	bool changed = false;
	for (const char *key : {"audio_source", "endpoint_source"}) {
		if (previous == obs_data_get_string(settings, key)) {
			obs_data_set_string(settings, key, renamed);
			changed = true;
		}
	}

	std::string tracked;
	bool listed = false;
	for (const std::string &name : splitNames(obs_data_get_string(settings, "sources"))) {
		listed |= name == previous;
		tracked += (tracked.empty() ? "" : ", ") + (name == previous ? renamed : name);
	}
	if (listed)
		obs_data_set_string(settings, "sources", tracked.c_str());

	if (changed || listed)
		obs_source_update(emitter->source, settings);
}

void *emitterCreate(obs_data_t *settings, obs_source_t *source)
{
	registerBuiltinModules();

	EmitterSource *emitter = new EmitterSource();
	emitter->source = source;
	emitter->filter = obs_source_get_type(source) == OBS_SOURCE_TYPE_FILTER;
	emitter->margin = static_cast<float>(obs_data_get_int(settings, "filter_margin"));
	emitter->system.setEmitting(obs_data_get_bool(settings, "emitting"));
	applyConfiguration(emitter, serialize::configFromData(settings));
	registerTriggers(emitter, source);
	signal_handler_connect(obs_get_signal_handler(), "source_rename", onSourceRename, emitter);
	return emitter;
}

void emitterDestroy(void *data)
{
	EmitterSource *emitter = static_cast<EmitterSource *>(data);
	if (!emitter)
		return;

	signal_handler_disconnect(obs_get_signal_handler(), "source_rename", onSourceRename, emitter);
	unregisterTriggers(emitter);
	obs_weak_source_release(emitter->scene);
	delete emitter;
}

void emitterUpdate(void *data, obs_data_t *settings)
{
	EmitterSource *emitter = static_cast<EmitterSource *>(data);
	const EmitterConfig config = serialize::configFromData(settings);

	std::lock_guard<std::mutex> lock(emitter->mutex);
	emitter->margin = static_cast<float>(obs_data_get_int(settings, "filter_margin"));
	applyConfiguration(emitter, config);
}

void emitterDefaults(obs_data_t *settings)
{
	registerBuiltinModules();
	serialize::configDefaults(settings);
	obs_data_set_default_bool(settings, "emitting", true);
}

obs_properties_t *emitterProperties(void *data)
{
	EmitterSource *emitter = static_cast<EmitterSource *>(data);
	return buildEmitterProperties(emitter ? emitter->source : nullptr);
}

uint32_t emitterWidth(void *data)
{
	EmitterSource *emitter = static_cast<EmitterSource *>(data);
	std::lock_guard<std::mutex> lock(emitter->mutex);
	return emitter->system.config().emission.width + static_cast<uint32_t>(emitter->margin) * 2;
}

uint32_t emitterHeight(void *data)
{
	EmitterSource *emitter = static_cast<EmitterSource *>(data);
	std::lock_guard<std::mutex> lock(emitter->mutex);
	return emitter->system.config().emission.height + static_cast<uint32_t>(emitter->margin) * 2;
}

void emitterTick(void *data, float seconds)
{
	EmitterSource *emitter = static_cast<EmitterSource *>(data);

	// Nothing simulates an emitter nobody can see. A filter is on screen when its source is.
	obs_source_t *shown = emitter->filter ? obs_filter_get_parent(emitter->source) : emitter->source;
	if (!shown || !obs_source_showing(shown)) {
		std::lock_guard<std::mutex> lock(emitter->mutex);
		emitter->pendingBursts = 0;
		return;
	}

	// Walking OBS' scene list touches OBS locks, so it happens between our own locks rather
	// than under them.
	SceneWalk walk;
	std::string targetName;
	Vec2 anchor, size;
	float padding = 0.0f;
	{
		std::lock_guard<std::mutex> lock(emitter->mutex);

		// A filter follows its source's size; resizing keeps live atoms, so this is cheap.
		uint32_t targetWidth = 0, targetHeight = 0;
		if (emitter->filter && filterTargetSize(emitter->source, targetWidth, targetHeight) &&
		    (targetWidth != emitter->base.emission.width || targetHeight != emitter->base.emission.height))
			applyConfiguration(emitter, emitter->base);

		// The audio source may not have existed when the settings were applied: sources load
		// in no particular order.
		emitter->audioRetry -= seconds;
		if (emitter->audioRetry <= 0.0f) {
			emitter->audioRetry = 1.0f;
			emitter->audio.attach(emitter->base.audio.sourceName);
		}

		const EmitterConfig &config = emitter->base;
		walk.self = emitter->source;
		size = {static_cast<float>(config.emission.width), static_cast<float>(config.emission.height)};
		anchor = emitter->anchor;
		padding = config.scene.padding;

		if (emitter->system.needsHostTarget())
			targetName = config.physics.endpoint.sourceName;

		walk.trackAll = config.scene.trackAll;
		walk.wantObjects = walk.trackAll || !emitter->trackedNames.empty();
		// Only pay for the copy when a scene walk is actually going to happen.
		if (walk.wantObjects && !walk.trackAll)
			walk.names = emitter->trackedNames;
	}

	walk.targetName = targetName.empty() ? nullptr : targetName.c_str();
	// A filter is not a scene item of its own, so it has nothing to resolve in a scene.
	matrix4 emitterInverse;
	if (!emitter->filter && (walk.targetName || walk.wantObjects))
		resolveScene(emitter, walk, seconds);
	const bool placed = walk.foundSelf && matrix4_inv(&emitterInverse, &walk.selfBox);

	std::lock_guard<std::mutex> lock(emitter->mutex);
	emitter->time += seconds;

	// Modulation runs on the saved configuration, so routes always modulate the same baseline
	// instead of compounding frame after frame.
	ModContext modContext;
	modContext.time = emitter->time;
	modContext.dt = seconds;
	modContext.audio = emitter->audio.levels();

	emitter->system.updateValues(
		[&](EmitterConfig &live) { return emitter->modulation.applyInPlace(emitter->base, modContext, live); });

	SimContext context;
	if (placed && walk.foundTarget) {
		const Vec2 target = mapIntoEmitter(walk.targetBox, emitterInverse, anchor);
		context.hasTarget = true;
		context.target = {target.x * emitter->system.width(), target.y * emitter->system.height()};
	}
	for (size_t i = 0; placed && i < walk.boxes.size(); ++i)
		context.objects.push_back(objectFromBox(walk.boxes[i], emitterInverse, size, padding));

	if (emitter->pendingBursts > 0) {
		emitter->system.burst(emitter->pendingBursts);
		emitter->pendingBursts = 0;
	}

	emitter->system.update(seconds, std::move(context));
	emitter->renderer.invalidate();
}

void emitterRender(void *data, gs_effect_t *effect)
{
	(void)effect;
	EmitterSource *emitter = static_cast<EmitterSource *>(data);

	std::lock_guard<std::mutex> lock(emitter->mutex);
	emitter->renderer.render(emitter->system);
}

/// The filter passes its source through in the source's own colour space, so an HDR source stays
/// HDR instead of being tone-mapped down to fit an 8-bit buffer.
gs_color_space filterColorSpace(void *data, size_t count, const gs_color_space *preferred)
{
	(void)count;
	(void)preferred;
	const gs_color_space spaces[] = {GS_CS_SRGB, GS_CS_SRGB_16F, GS_CS_709_EXTENDED};
	return obs_source_get_color_space(obs_filter_get_target(static_cast<EmitterSource *>(data)->source),
					  OBS_COUNTOF(spaces), spaces);
}

void filterRender(void *data, gs_effect_t *effect)
{
	(void)effect;
	EmitterSource *emitter = static_cast<EmitterSource *>(data);
	obs_source_t *target = obs_filter_get_target(emitter->source);
	const gs_color_space space = filterColorSpace(emitter, 0, nullptr);
	if (!target || !obs_source_process_filter_begin_with_color_space(
			       emitter->source, gs_get_format_from_space(space), space, OBS_ALLOW_DIRECT_RENDERING))
		return;

	// Atom colours are sRGB values; a linear target needs them converted as they are drawn.
	const bool linear = space == GS_CS_709_EXTENDED;
	std::lock_guard<std::mutex> lock(emitter->mutex);
	const float margin = emitter->margin;
	gs_matrix_push();
	gs_matrix_translate3f(margin, margin, 0.0f);
	emitter->renderer.render(emitter->system, AtomRenderer::Pass::Behind, margin, linear);
	obs_source_process_filter_end(emitter->source, obs_get_base_effect(OBS_EFFECT_DEFAULT),
				      obs_source_get_base_width(target), obs_source_get_base_height(target));
	emitter->renderer.render(emitter->system, AtomRenderer::Pass::Front, margin, linear);
	gs_matrix_pop();
}

void filterDefaults(obs_data_t *settings)
{
	emitterDefaults(settings);
	obs_data_set_default_int(settings, "filter_margin", 64);
}

obs_source_info makeEmitterInfo()
{
	obs_source_info info = {};
	info.id = kEmitterSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW;
	info.icon_type = OBS_ICON_TYPE_CUSTOM;
	info.get_name = emitterGetName;
	info.create = emitterCreate;
	info.destroy = emitterDestroy;
	info.update = emitterUpdate;
	info.get_defaults = emitterDefaults;
	info.get_properties = emitterProperties;
	info.get_width = emitterWidth;
	info.get_height = emitterHeight;
	info.video_tick = emitterTick;
	info.video_render = emitterRender;
	return info;
}

obs_source_info makeFilterInfo()
{
	obs_source_info info = makeEmitterInfo();
	info.id = kFilterSourceId;
	info.type = OBS_SOURCE_TYPE_FILTER;
	info.output_flags = OBS_SOURCE_VIDEO;
	info.get_name = [](void *) {
		return obs_module_text("Atom.Filter");
	};
	info.get_defaults = filterDefaults;
	info.video_render = filterRender;
	info.video_get_color_space = filterColorSpace;
	return info;
}

} // namespace

void registerEmitterSource()
{
	static obs_source_info info = makeEmitterInfo();
	static obs_source_info filterInfo = makeFilterInfo();
	obs_register_source(&info);
	obs_register_source(&filterInfo);
}

EmitterConfig configOfSource(obs_source_t *source)
{
	if (!source)
		return EmitterConfig{};

	obs_data_t *settings = obs_source_get_settings(source);
	EmitterConfig config = serialize::configFromData(settings);
	obs_data_release(settings);
	fitToTarget(source, config);
	return config;
}

void applyConfigToSource(obs_source_t *source, const EmitterConfig &config)
{
	if (!source)
		return;

	// One write and one update: the source reconfigures itself once, rather than once per
	// section the designer touched.
	obs_data_t *settings = obs_source_get_settings(source);
	serialize::configToData(settings, config);
	obs_source_update(source, settings);
	obs_data_release(settings);
}

} // namespace atom
