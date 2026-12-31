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

#include "atom-math.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace atom {

/// Upper bound on recorded trail samples per atom. Trails interpolate between recorded samples, so
/// this caps memory rather than visual length.
constexpr size_t kMaxTrailPoints = 32;

constexpr uint32_t kNoTrail = 0xFFFFFFFFu;

/// One simulated particle.
///
/// Kept deliberately plain: every per-atom value a module might want to vary lives here, so
/// behaviours can be added without touching the pool or the renderer.
struct Atom {
	Vec2 pos;
	Vec2 vel;
	Vec2 spawnPos;

	float age = 0.0f;
	float life = 1.0f;

	/// Base size in pixels before size-over-life shaping.
	float size = 8.0f;
	float rotation = 0.0f;
	float rotationVelocity = 0.0f;

	/// Per-atom colour/alpha multiplier produced by the Offset section.
	Color tint{1.0f, 1.0f, 1.0f, 1.0f};
	/// Per-atom hue rotation in turns, also from the Offset section.
	float hueShift = 0.0f;

	/// Stable per-atom randoms in [0, 1). Modules can use these for anything that must stay
	/// consistent across frames (flicker phase, sprite frame choice, ...).
	float randomA = 0.0f;
	float randomB = 0.0f;
	float randomC = 0.0f;

	/// Index into the design's layer list.
	uint16_t layer = 0;
	/// Set by behaviours (endpoint arrival, collisions, ...) to retire the atom early.
	bool expired = false;
	/// Set by a behaviour that moved the atom somewhere else outright (wrapping at a bound), so
	/// its trail starts over instead of being drawn across the jump.
	bool teleported = false;
	/// Index of the atom's TrailHistory in the system's pool, or kNoTrail. Only atoms of a kind
	/// that draws a trail carry one.
	uint32_t trail = kNoTrail;

	float normalizedAge() const { return life > 1e-6f ? saturate(age / life) : 1.0f; }
};

/// Ring buffer of past positions for one atom, recorded only when its layer draws a trail.
struct TrailHistory {
	std::array<Vec2, kMaxTrailPoints> points{};
	uint8_t count = 0;
	uint8_t head = 0;
	float sampleTimer = 0.0f;

	void clear()
	{
		count = 0;
		head = 0;
		sampleTimer = 0.0f;
	}

	void push(const Vec2 &p)
	{
		points[head] = p;
		head = static_cast<uint8_t>((head + 1) % kMaxTrailPoints);
		if (count < kMaxTrailPoints)
			++count;
	}

	/// `index` 0 is the most recently recorded sample.
	const Vec2 &at(size_t index) const
	{
		const size_t slot = (head + kMaxTrailPoints - 1 - (index % kMaxTrailPoints)) % kMaxTrailPoints;
		return points[slot];
	}
};

/// Another source in the scene, expressed in the emitter's own pixel space.
///
/// The host resolves these; behaviours only ever see rectangles, so collision and attraction work
/// the same whether the rectangle came from OBS or from a test.
struct SceneObject {
	Vec2 center;
	Vec2 halfSize{1.0f, 1.0f};
	/// Rotation in degrees. Collision tests run in the object's own frame.
	float rotation = 0.0f;

	/// Point transformed into the object's unrotated frame.
	Vec2 toLocal(const Vec2 &point) const
	{
		const Vec2 delta = point - center;
		const float radians = deg2rad(-rotation);
		const float c = std::cos(radians);
		const float s = std::sin(radians);
		return {delta.x * c - delta.y * s, delta.x * s + delta.y * c};
	}

	Vec2 toWorldDirection(const Vec2 &local) const
	{
		const float radians = deg2rad(rotation);
		const float c = std::cos(radians);
		const float s = std::sin(radians);
		return {local.x * c - local.y * s, local.x * s + local.y * c};
	}

	/// Signed distance from a point to the rectangle, negative inside, plus the outward normal
	/// to push against.
	float distance(const Vec2 &point, Vec2 &normal) const
	{
		// One sine and cosine serve both directions of the transform; collision asks this for
		// every atom against every tracked object.
		const float radians = deg2rad(rotation);
		const float c = std::cos(radians);
		const float s = std::sin(radians);
		const auto toWorld = [c, s](const Vec2 &v) {
			return Vec2{v.x * c - v.y * s, v.x * s + v.y * c};
		};

		const Vec2 delta = point - center;
		const Vec2 local{delta.x * c + delta.y * s, delta.y * c - delta.x * s};
		const Vec2 half{std::max(0.5f, halfSize.x), std::max(0.5f, halfSize.y)};
		const Vec2 outside{std::abs(local.x) - half.x, std::abs(local.y) - half.y};

		if (outside.x > 0.0f || outside.y > 0.0f) {
			const Vec2 clamped{std::max(outside.x, 0.0f), std::max(outside.y, 0.0f)};
			// Away from the nearest point of the rectangle: a face's own normal beside a face,
			// and the direction from the corner itself past a corner.
			const Vec2 localNormal{local.x < 0.0f ? -clamped.x : clamped.x,
					       local.y < 0.0f ? -clamped.y : clamped.y};
			normal = toWorld(localNormal.normalized());
			return clamped.length();
		}

		// Inside: leave through the nearest face.
		const Vec2 localNormal = outside.x > outside.y ? Vec2{local.x < 0.0f ? -1.0f : 1.0f, 0.0f}
							       : Vec2{0.0f, local.y < 0.0f ? -1.0f : 1.0f};
		normal = toWorld(localNormal);
		return std::max(outside.x, outside.y);
	}

	bool contains(const Vec2 &point) const
	{
		Vec2 normal;
		return distance(point, normal) < 0.0f;
	}

	/// Where a point moving from `from` by `move` first meets the rectangle grown by `margin`,
	/// as a fraction of the move, with the normal of the face it meets. False if it misses, or
	/// starts inside. This is what stops a fast atom stepping clean over a thin source.
	bool sweep(const Vec2 &from, const Vec2 &move, float margin, float &fraction, Vec2 &normal) const
	{
		const float radians = deg2rad(rotation);
		const float c = std::cos(radians);
		const float s = std::sin(radians);
		const Vec2 delta = from - center;
		const float start[2] = {delta.x * c + delta.y * s, delta.y * c - delta.x * s};
		const float step[2] = {move.x * c + move.y * s, move.y * c - move.x * s};
		const float half[2] = {std::max(0.5f, halfSize.x) + margin, std::max(0.5f, halfSize.y) + margin};

		float enter = 0.0f;
		float leave = 1.0f;
		Vec2 face;
		for (int axis = 0; axis < 2; ++axis) {
			if (std::abs(step[axis]) < 1e-6f) {
				if (std::abs(start[axis]) > half[axis])
					return false;
				continue;
			}
			const float side = step[axis] > 0.0f ? -1.0f : 1.0f;
			const float in = (side * half[axis] - start[axis]) / step[axis];
			const float out = (-side * half[axis] - start[axis]) / step[axis];
			if (in > enter) {
				enter = in;
				face = axis == 0 ? Vec2{side, 0.0f} : Vec2{0.0f, side};
			}
			leave = std::min(leave, out);
		}
		if (enter <= 0.0f || enter > leave)
			return false;

		fraction = enter;
		normal = {face.x * c - face.y * s, face.x * s + face.y * c};
		return true;
	}
};

/// Everything the simulation needs from its host each frame.
///
/// The core never talks to OBS: the host resolves things like "where is that other source right
/// now" and hands the answer over through this struct.
struct SimContext {
	/// Emitter surface size in pixels.
	float width = 640.0f;
	float height = 360.0f;

	/// Resolved destination endpoint in emitter-local pixels, when one is configured and available.
	bool hasTarget = false;
	Vec2 target;

	/// Seconds since the source was created; used for time-varying fields such as turbulence.
	double time = 0.0;

	/// Other scene sources the emitter tracks, for collision and attraction behaviours.
	std::vector<SceneObject> objects;

	Vec2 center() const { return {width * 0.5f, height * 0.5f}; }
};

} // namespace atom
