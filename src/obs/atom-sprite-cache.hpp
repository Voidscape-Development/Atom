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

#pragma once

#include "atom-core/atom-modules.hpp"

#include <graphics/graphics.h>

#include <ctime>
#include <future>
#include <map>
#include <memory>
#include <string>

namespace atom {

/// Rasterizes procedural SpriteShape masks into GPU textures and keeps them around.
///
/// Sprites are pure functions of their parameters, so one texture per (sprite, parameters) pair is
/// shared by every source using it. Only the most recently used are kept: a slider that feeds a
/// sprite parameter makes a new texture for every value it passes through.
class SpriteCache {
public:
	static SpriteCache &instance();

	/// Must be called inside a graphics context. Returns nullptr if the sprite cannot be built.
	/// The texture is good for the draw it was asked for; a later call may retire it.
	gs_texture_t *texture(const std::string &spriteId, const ParamBag &params, const std::string &imagePath);

	/// Frees every cached texture. Must be called inside a graphics context.
	void clear();

private:
	/// An image the user chose. It is decoded on a worker, so the render thread never waits on a
	/// disk, and its file is looked at again once a second so an edited image shows up.
	struct Pixels {
		uint8_t *data = nullptr;
		enum gs_color_format format = GS_UNKNOWN;
		uint32_t width = 0;
		uint32_t height = 0;
	};

	struct Image {
		gs_texture_t *texture = nullptr;
		std::future<Pixels> decoding;
		time_t modified = 0;
		uint64_t checked = 0;
	};

	struct Entry {
		/// The procedural mask; for an image sprite, the placeholder until the image has loaded.
		gs_texture_t *mask = nullptr;
		std::unique_ptr<Image> image;
		uint64_t lastUsed = 0;
	};

	SpriteCache() = default;
	~SpriteCache() = default;

	static gs_texture_t *imageTexture(Image &image, const std::string &path);
	static void release(Entry &entry);

	std::map<std::string, Entry> entries_;
	uint64_t uses_ = 0;
};

} // namespace atom
