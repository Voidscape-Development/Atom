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

#include "atom-config.hpp"
#include "atom-modules.hpp"
#include "atom-visual.hpp"

#include <memory>
#include <vector>

namespace atom {

/// The simulation. Owns the atom pool, the configured modules and the emission schedule.
///
/// Contains no OBS calls at all, which is what lets the designer window run the exact same
/// simulation as the source it is editing.
class AtomSystem {
public:
	AtomSystem();
	~AtomSystem();

	AtomSystem(const AtomSystem &) = delete;
	AtomSystem &operator=(const AtomSystem &) = delete;

	/// Applies a new configuration, rebuilding modules. Live atoms are kept unless the emitter
	/// shape or the design's layer count changed in a way that invalidates them.
	void configure(const EmitterConfig &config);

	/// Lets `fn(EmitterConfig &)` adjust numeric emission, physics and render values of the live
	/// configuration in place, then picks the new values up if it returns true.
	///
	/// This is the per-frame path used by modulation: nothing is copied, compared or rebuilt, so
	/// `fn` must not change which modules are selected, their parameters or the design. Use
	/// configure() for those.
	template<typename Fn> void updateValues(Fn &&fn)
	{
		if (fn(config_))
			valuesChanged();
	}

	const EmitterConfig &config() const { return config_; }

	/// Advances the simulation. `context` only needs the host-resolved fields filled in
	/// (`hasTarget` / `target`); size and time are taken from the config and the internal clock.
	void update(float dt, SimContext context);

	/// Emits `count` atoms immediately, regardless of the emission mode.
	void burst(int count);

	/// Removes every live atom and resets the emission schedule.
	void reset();

	/// Runs the simulation forward without drawing, so a freshly created emitter already looks
	/// settled. Called automatically by configure() when prewarm is enabled.
	void prewarm(const SimContext &context);

	void setEmitting(bool emitting) { emitting_ = emitting; }
	bool emitting() const { return emitting_; }

	const std::vector<Atom> &atoms() const { return atoms_; }
	/// The atom's recorded path, or nullptr if its kind draws no trail.
	const TrailHistory *trailOf(const Atom &atom) const
	{
		return atom.trail < trails_.size() ? &trails_[atom.trail] : nullptr;
	}
	bool trailsEnabled() const { return trailsEnabled_; }
	size_t count() const { return atoms_.size(); }

	const DesignEvaluator &evaluator() const { return evaluator_; }

	/// True when the configured endpoint needs the host to look up an OBS source and fill
	/// SimContext::target.
	bool needsHostTarget() const;

	/// Emitter surface size in pixels, straight from the config.
	float width() const { return static_cast<float>(config_.emission.width); }
	float height() const { return static_cast<float>(config_.emission.height); }

private:
	enum class DirectionMode : uint8_t { Angle, ShapeNormal, Outward, Inward, Random, Endpoint };
	enum class ArrivalMode : uint8_t { Attract, Arrive, Orbit };

	/// Forces that are the same for every atom in a step, worked out once per update().
	struct StepConstants {
		Vec2 gravity;
		float damping = 1.0f;
		float turbulenceScale = 1.0f;
	};

	void applyConfig(const EmitterConfig &config, bool allowPrewarm);
	void cacheModes();
	void valuesChanged();
	void enforceAtomLimit();
	void rebuildModules();
	void spawn(size_t count, const SimContext &context);
	void spawnOne(const SimContext &context);
	void applyForces(Atom &atom, float dt, const SimContext &context);
	void applyEndpoint(Atom &atom, float dt);
	void recordTrail(Atom &atom, float dt);
	void giveTrail(size_t index);
	void dropTrail(size_t index);
	void seed();
	void retire(size_t index);
	Vec2 endpointFor(const Atom &atom) const;

	EmitterConfig config_;
	DesignEvaluator evaluator_;

	std::unique_ptr<EmitterShape> shape_;
	std::unique_ptr<EndpointProvider> endpoint_;
	std::vector<std::unique_ptr<Behavior>> behaviors_;

	std::vector<Atom> atoms_;
	/// Trail histories of the atoms that have one, and the atom each belongs to. A history is a
	/// few hundred bytes, so atoms of kinds without a trail do not carry one.
	std::vector<TrailHistory> trails_;
	std::vector<uint32_t> trailOwners_;
	bool trailsEnabled_ = false;

	Random random_;
	SimContext context_;

	/// Double, like every clock here: a float loses whole milliseconds after a few hours on air.
	double time_ = 0.0;
	float spawnAccumulator_ = 0.0f;
	float burstTimer_ = 0.0f;
	bool emitting_ = true;
	bool configured_ = false;
	bool hasEndpointTarget_ = false;
	Vec2 endpointTarget_;

	/// Id strings resolved once per configuration; the per-atom loops only ever see these.
	DirectionMode directionMode_ = DirectionMode::Angle;
	ArrivalMode arrivalMode_ = ArrivalMode::Attract;
	bool emitsContinuously_ = true;
	bool emitsBursts_ = false;
	StepConstants step_;
};

} // namespace atom
