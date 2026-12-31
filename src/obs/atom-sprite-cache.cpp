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

#include "atom-sprite-cache.hpp"
#include "plugin-support.h"

#include <obs-module.h>
#include <util/platform.h>

#include <chrono>
#include <sys/stat.h>
#include <vector>

namespace atom {

namespace {

/// Sprite masks are rasterized at this resolution; atoms are almost always drawn smaller, so the
/// GPU's linear filtering does the rest.
constexpr uint32_t kSpriteResolution = 128;
/// Samples per axis inside each texel. Cheap anti-aliasing for hard-edged shapes.
constexpr int kSupersample = 2;
/// Textures kept before the least recently used one is retired. Far more than a scene draws with
/// at once, far fewer than an afternoon of dragging sliders produces.
constexpr size_t kMaxSprites = 64;

std::string valueKey(const Value &value)
{
	if (const bool *b = std::get_if<bool>(&value))
		return *b ? "1" : "0";
	if (const int64_t *i = std::get_if<int64_t>(&value))
		return std::to_string(*i);
	if (const double *d = std::get_if<double>(&value))
		return std::to_string(*d);
	if (const std::string *s = std::get_if<std::string>(&value))
		return *s;
	if (const Color *c = std::get_if<Color>(&value))
		return std::to_string(c->toRGBA());
	if (const Vec2 *v = std::get_if<Vec2>(&value))
		return std::to_string(v->x) + "," + std::to_string(v->y);
	return "?";
}

std::string spriteCacheKey(const std::string &spriteId, const ParamBag &params, const std::string &imagePath)
{
	std::string key = spriteId;
	for (const auto &entry : params.values()) {
		key += '|';
		key += entry.first;
		key += '=';
		key += valueKey(entry.second);
	}
	if (!imagePath.empty()) {
		key += "|@";
		key += imagePath;
	}
	return key;
}

/// Rasterizes a mask to CPU memory as 8-bit coverage.
std::vector<uint8_t> rasterize(const std::string &spriteId, const ParamBag &params, uint32_t size)
{
	std::vector<uint8_t> mask(static_cast<size_t>(size) * size, 0);

	std::unique_ptr<SpriteShape> shape = SpriteRegistry::instance().create(spriteId);
	if (!shape)
		shape = SpriteRegistry::instance().create("soft_circle");
	if (!shape)
		return mask;

	ParamBag configured = params;
	configured.applyDefaults(SpriteRegistry::instance().schemaFor(spriteId));
	shape->configure(configured);

	const float step = 2.0f / static_cast<float>(size);
	const float subStep = step / static_cast<float>(kSupersample);
	const float weight = 1.0f / static_cast<float>(kSupersample * kSupersample);

	for (uint32_t y = 0; y < size; ++y) {
		for (uint32_t x = 0; x < size; ++x) {
			float coverage = 0.0f;
			for (int sy = 0; sy < kSupersample; ++sy) {
				for (int sx = 0; sx < kSupersample; ++sx) {
					const float u = -1.0f + (static_cast<float>(x) + 0.5f) * step +
							(static_cast<float>(sx) - 0.5f) * subStep;
					const float v = -1.0f + (static_cast<float>(y) + 0.5f) * step +
							(static_cast<float>(sy) - 0.5f) * subStep;
					coverage += saturate(shape->sample(u, v)) * weight;
				}
			}
			mask[static_cast<size_t>(y) * size + x] =
				static_cast<uint8_t>(saturate(coverage) * 255.0f + 0.5f);
		}
	}

	return mask;
}

} // namespace

SpriteCache &SpriteCache::instance()
{
	static SpriteCache cache;
	return cache;
}

gs_texture_t *SpriteCache::imageTexture(Image &image, const std::string &path)
{
	const uint64_t now = os_gettime_ns();
	if (!image.decoding.valid() && (image.checked == 0 || now - image.checked > 1000000000ull)) {
		struct stat info = {};
		const time_t modified = os_stat(path.c_str(), &info) == 0 ? info.st_mtime : 0;
		if (image.checked == 0 || modified != image.modified) {
			image.decoding = std::async(std::launch::async, [path] {
				Pixels pixels;
				pixels.data = gs_create_texture_file_data(path.c_str(), &pixels.format, &pixels.width,
									  &pixels.height);
				return pixels;
			});
		}
		image.modified = modified;
		image.checked = now;
	}

	if (image.decoding.valid() && image.decoding.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
		const Pixels loaded = image.decoding.get();
		const uint8_t *levels[1] = {loaded.data};
		gs_texture_t *texture =
			loaded.data ? gs_texture_create(loaded.width, loaded.height, loaded.format, 1, levels, 0)
				    : nullptr;
		bfree(loaded.data);
		// A file caught half-written fails to decode; what was showing stays until it loads.
		if (texture) {
			gs_texture_destroy(image.texture);
			image.texture = texture;
		} else {
			obs_log(LOG_WARNING, "could not load atom image '%s'", path.c_str());
		}
	}
	return image.texture;
}

gs_texture_t *SpriteCache::texture(const std::string &spriteId, const ParamBag &params, const std::string &imagePath)
{
	const std::string key = spriteCacheKey(spriteId, params, imagePath);
	const auto found = entries_.find(key);
	const bool created = found == entries_.end();
	Entry &entry = created ? entries_[key] : found->second;
	entry.lastUsed = ++uses_;

	if (created) {
		const std::vector<uint8_t> mask = rasterize(spriteId, params, kSpriteResolution);

		// White RGB with the mask in alpha keeps the shader a single multiply against the
		// atom's colour.
		std::vector<uint8_t> rgba(mask.size() * 4, 255);
		for (size_t i = 0; i < mask.size(); ++i)
			rgba[i * 4 + 3] = mask[i];

		const uint8_t *levels[1] = {rgba.data()};
		entry.mask = gs_texture_create(kSpriteResolution, kSpriteResolution, GS_RGBA, 1, levels, 0);

		const std::unique_ptr<SpriteShape> shape = SpriteRegistry::instance().create(spriteId);
		if (shape && shape->usesImage() && !imagePath.empty())
			entry.image = std::make_unique<Image>();

		if (entries_.size() > kMaxSprites) {
			auto oldest = entries_.begin();
			for (auto it = entries_.begin(); it != entries_.end(); ++it) {
				if (it->second.lastUsed < oldest->second.lastUsed)
					oldest = it;
			}
			release(oldest->second);
			entries_.erase(oldest);
		}
	}

	gs_texture_t *image = entry.image ? imageTexture(*entry.image, imagePath) : nullptr;
	return image ? image : entry.mask;
}

void SpriteCache::release(Entry &entry)
{
	gs_texture_destroy(entry.mask);
	if (entry.image) {
		if (entry.image->decoding.valid())
			bfree(entry.image->decoding.get().data);
		gs_texture_destroy(entry.image->texture);
	}
}

void SpriteCache::clear()
{
	for (auto &entry : entries_)
		release(entry.second);
	entries_.clear();
}

} // namespace atom
