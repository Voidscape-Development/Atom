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

#include "atom-system.hpp"
#include "atom-noise.hpp"

namespace atom {

namespace {

/// Pixels per second squared at endpoint strength 1.0.
constexpr float kAttractScale = 500.0f;
/// Longest frame the simulation will integrate in one go, so a stall does not teleport atoms.
constexpr float kMaxTimeStep = 1.0f / 20.0f;
/// Prewarming steps at the usual frame rate, until that would take more than this many steps;
/// then the steps grow instead. It runs under the source's lock while the stream is rendering, so
/// what it may cost is bounded rather than what it may cover.
constexpr float kPrewarmStep = 1.0f / 60.0f;
constexpr int kMaxPrewarmSteps = 240;

} // namespace

AtomSystem::AtomSystem() : random_(0x1234567u)
{
	registerBuiltinModules();
	// A freshly constructed system must not prewarm: the caller is about to configure it, and
	// atoms from the default design would linger into the real configuration.
	applyConfig(EmitterConfig{}, false);
}

AtomSystem::~AtomSystem() = default;

void AtomSystem::configure(const EmitterConfig &config)
{
	applyConfig(config, true);
}

namespace {

/// True when two configurations select exactly the same modules, so only values changed.
///
/// Modulation rewrites the config every frame; without this the module objects would be destroyed
/// and rebuilt sixty times a second for nothing.
bool sameModules(const EmitterConfig &a, const EmitterConfig &b)
{
	if (a.emission.shapeId != b.emission.shapeId || a.physics.falloffId != b.physics.falloffId ||
	    a.physics.endpoint.modeId != b.physics.endpoint.modeId ||
	    a.emission.shapeParams.values() != b.emission.shapeParams.values() ||
	    a.physics.falloffParams.values() != b.physics.falloffParams.values())
		return false;

	if (a.physics.extras.size() != b.physics.extras.size())
		return false;
	for (size_t i = 0; i < a.physics.extras.size(); ++i) {
		if (a.physics.extras[i].id != b.physics.extras[i].id ||
		    a.physics.extras[i].enabled != b.physics.extras[i].enabled ||
		    a.physics.extras[i].params.values() != b.physics.extras[i].params.values())
			return false;
	}

	if (a.design.layers.size() != b.design.layers.size())
		return false;
	for (size_t i = 0; i < a.design.layers.size(); ++i) {
		const AtomLayer &x = a.design.layers[i];
		const AtomLayer &y = b.design.layers[i];
		if (x.fade.pathId != y.fade.pathId || x.trail.styleId != y.trail.styleId ||
		    x.trail.enabled != y.trail.enabled || x.fade.pathParams.values() != y.fade.pathParams.values() ||
		    x.trail.styleParams.values() != y.trail.styleParams.values())
			return false;
	}

	return true;
}

} // namespace

void AtomSystem::applyConfig(const EmitterConfig &config, bool allowPrewarm)
{
	const bool shapeChanged = config.emission.shapeId != config_.emission.shapeId;
	const bool layerCountChanged = config.design.layers.size() != config_.design.layers.size();
	const bool modulesUnchanged = configured_ && sameModules(config, config_);
	// Not on every configuration: the designer applies one for each slider step, and starting the
	// sequence over each time would spawn the same atom again and again.
	const bool reseed = !configured_ || config.emission.randomSeed != config_.emission.randomSeed ||
			    config.emission.seed != config_.emission.seed;

	config_ = config;
	configured_ = true;

	if (config_.design.layers.empty())
		config_.design = AtomDesign::defaultDesign();

	if (reseed)
		seed();

	if (modulesUnchanged)
		evaluator_.refreshValues(config_.design, config_.physics, config_.render);
	else
		rebuildModules();

	cacheModes();

	context_.width = width();
	context_.height = height();

	if (layerCountChanged) {
		for (Atom &atom : atoms_)
			atom.layer = static_cast<uint16_t>(std::min<size_t>(
				atom.layer, config_.design.layers.empty() ? 0 : config_.design.layers.size() - 1));
	}

	// Live atoms gain or lose a trail with their kind; those that keep one keep its history.
	trailsEnabled_ = config_.design.anyTrails();
	for (size_t i = 0; i < atoms_.size(); ++i) {
		const bool wanted = config_.design.layers[atoms_[i].layer].trail.enabled;
		if (wanted && atoms_[i].trail == kNoTrail)
			giveTrail(i);
		else if (!wanted)
			dropTrail(i);
	}

	if (shapeChanged)
		spawnAccumulator_ = 0.0f;

	enforceAtomLimit();

	if (allowPrewarm && config_.emission.prewarm && atoms_.empty())
		prewarm(context_);
}

void AtomSystem::cacheModes()
{
	const std::string &direction = config_.emission.directionModeId;
	directionMode_ = direction == "shape_normal" ? DirectionMode::ShapeNormal
			 : direction == "outward"    ? DirectionMode::Outward
			 : direction == "inward"     ? DirectionMode::Inward
			 : direction == "random"     ? DirectionMode::Random
			 : direction == "endpoint"   ? DirectionMode::Endpoint
						     : DirectionMode::Angle;

	const std::string &arrival = config_.physics.endpoint.arrivalId;
	arrivalMode_ = arrival == "arrive" ? ArrivalMode::Arrive
					   : (arrival == "orbit" ? ArrivalMode::Orbit : ArrivalMode::Attract);

	emitsContinuously_ = config_.emission.modeId != "burst";
	emitsBursts_ = config_.emission.modeId != "continuous";
}

void AtomSystem::enforceAtomLimit()
{
	const size_t maxAtoms = static_cast<size_t>(std::max(1, config_.emission.maxAtoms));
	while (atoms_.size() > maxAtoms)
		retire(atoms_.size() - 1);
}

void AtomSystem::valuesChanged()
{
	evaluator_.setRender(config_.render);
	context_.width = width();
	context_.height = height();
	enforceAtomLimit();
}

void AtomSystem::rebuildModules()
{
	shape_ = EmitterShapeRegistry::instance().create(config_.emission.shapeId);
	if (!shape_)
		shape_ = EmitterShapeRegistry::instance().create("box");
	if (shape_) {
		ParamBag params = config_.emission.shapeParams;
		params.applyDefaults(EmitterShapeRegistry::instance().schemaFor(config_.emission.shapeId));
		shape_->configure(params);
	}

	endpoint_ = EndpointRegistry::instance().create(config_.physics.endpoint.modeId);
	if (!endpoint_)
		endpoint_ = EndpointRegistry::instance().create("none");

	behaviors_.clear();
	for (const BehaviorInstance &instance : config_.physics.extras) {
		if (!instance.enabled)
			continue;
		std::unique_ptr<Behavior> behavior = BehaviorRegistry::instance().create(instance.id);
		if (!behavior)
			continue;
		ParamBag params = instance.params;
		params.applyDefaults(BehaviorRegistry::instance().schemaFor(instance.id));
		behavior->configure(params);
		behaviors_.push_back(std::move(behavior));
	}

	evaluator_.rebuild(config_.design, config_.physics, config_.render);
}

bool AtomSystem::needsHostTarget() const
{
	return endpoint_ && endpoint_->needsHostTarget();
}

void AtomSystem::seed()
{
	if (!config_.emission.randomSeed)
		random_.setSeed(static_cast<uint32_t>(config_.emission.seed) * 2654435761u + 1u);
}

void AtomSystem::giveTrail(size_t index)
{
	atoms_[index].trail = static_cast<uint32_t>(trails_.size());
	trails_.emplace_back();
	trails_.back().push(atoms_[index].pos);
	trailOwners_.push_back(static_cast<uint32_t>(index));
}

void AtomSystem::dropTrail(size_t index)
{
	const uint32_t slot = atoms_[index].trail;
	if (slot >= trails_.size())
		return;

	// The last history moves into the freed slot, and its atom is told where it went.
	trails_[slot] = trails_.back();
	trailOwners_[slot] = trailOwners_.back();
	atoms_[trailOwners_[slot]].trail = slot;
	trails_.pop_back();
	trailOwners_.pop_back();
	atoms_[index].trail = kNoTrail;
}

void AtomSystem::reset()
{
	// A fixed seed means the same effect every time it starts.
	seed();
	atoms_.clear();
	trails_.clear();
	trailOwners_.clear();
	spawnAccumulator_ = 0.0f;
	burstTimer_ = 0.0f;
	time_ = 0.0;
}

void AtomSystem::retire(size_t index)
{
	if (index >= atoms_.size())
		return;

	dropTrail(index);
	const size_t last = atoms_.size() - 1;
	if (index != last) {
		atoms_[index] = atoms_[last];
		if (atoms_[index].trail != kNoTrail)
			trailOwners_[atoms_[index].trail] = static_cast<uint32_t>(index);
	}
	atoms_.pop_back();
}

Vec2 AtomSystem::endpointFor(const Atom &atom) const
{
	const float scatter = config_.physics.endpoint.scatter;
	if (scatter <= 0.0f)
		return endpointTarget_;

	return endpointTarget_ + Vec2{(atom.randomA - 0.5f) * 2.0f * scatter, (atom.randomB - 0.5f) * 2.0f * scatter};
}

void AtomSystem::spawnOne(const SimContext &context)
{
	if (!shape_)
		return;

	const PhysicsConfig &physics = config_.physics;

	// The kind of atom comes first: how much it varies from its neighbours is up to its layer.
	const size_t layerIndex = config_.design.pickLayer(random_.next());
	const AtomLayer &layer = config_.design.layers[layerIndex];
	const OffsetConfig &offset = layer.offset;

	const SpawnSample sample = shape_->sample(random_, context);

	Atom atom;
	atom.pos = sample.position;
	if (offset.position > 0.0f)
		atom.pos += random_.insideUnitCircle() * offset.position;
	atom.spawnPos = atom.pos;

	// Direction.
	float angle = physics.emitAngle;
	const Vec2 fromCenter = (atom.pos - context.center());
	switch (directionMode_) {
	case DirectionMode::ShapeNormal: {
		const Vec2 normal = sample.normal.lengthSquared() > 0.0f ? sample.normal : fromCenter.normalized();
		angle = rad2deg(std::atan2(normal.y, normal.x));
		break;
	}
	case DirectionMode::Outward: {
		const Vec2 direction = fromCenter.lengthSquared() > 0.0f ? fromCenter.normalized()
									 : random_.onUnitCircle();
		angle = rad2deg(std::atan2(direction.y, direction.x));
		break;
	}
	case DirectionMode::Inward: {
		const Vec2 direction = (context.center() - atom.pos).normalized();
		angle = rad2deg(std::atan2(direction.y, direction.x));
		break;
	}
	case DirectionMode::Random:
		angle = random_.next() * 360.0f;
		break;
	case DirectionMode::Endpoint:
		if (hasEndpointTarget_) {
			const Vec2 direction = (endpointTarget_ - atom.pos).normalized();
			angle = rad2deg(std::atan2(direction.y, direction.x));
		}
		break;
	case DirectionMode::Angle:
		break;
	}

	angle += random_.nextSigned() * physics.emitSpread * 0.5f;
	if (offset.angle > 0.0f)
		angle += random_.nextSigned() * offset.angle;

	float speed = physics.initialSpeed;
	if (offset.speed > 0.0f)
		speed *= std::max(0.0f, 1.0f + random_.nextSigned() * offset.speed);
	atom.vel = angleToVector(angle) * speed;

	// Lifetime.
	atom.life = std::max(0.05f, physics.lifetime * (1.0f + random_.nextSigned() * offset.lifetime));
	if (offset.spawnPhase > 0.0f)
		atom.age = random_.next() * atom.life * saturate(offset.spawnPhase);

	// Per-atom randoms, used by behaviours, trails and fade paths.
	atom.randomA = random_.next();
	atom.randomB = random_.next();
	atom.randomC = random_.next();

	// Layer and size.
	atom.layer = static_cast<uint16_t>(layerIndex);
	atom.size = std::max(0.1f, layer.size.base * (1.0f + random_.nextSigned() * offset.size));

	// Rotation.
	atom.rotation = random_.next() * 360.0f * saturate(offset.rotation);
	atom.rotationVelocity = physics.spin * (1.0f + random_.nextSigned() * offset.rotation);

	// Colour scatter.
	atom.hueShift = random_.nextSigned() * offset.hue * 0.5f;
	if (offset.brightness > 0.0f) {
		const float brightness = std::max(0.0f, 1.0f + random_.nextSigned() * offset.brightness);
		atom.tint.r *= brightness;
		atom.tint.g *= brightness;
		atom.tint.b *= brightness;
	}
	if (offset.alpha > 0.0f)
		atom.tint.a *= std::max(0.0f, 1.0f - random_.next() * offset.alpha);

	atoms_.push_back(atom);
	if (layer.trail.enabled)
		giveTrail(atoms_.size() - 1);
}

void AtomSystem::spawn(size_t count, const SimContext &context)
{
	const size_t maxAtoms = static_cast<size_t>(std::max(1, config_.emission.maxAtoms));
	for (size_t i = 0; i < count && atoms_.size() < maxAtoms; ++i)
		spawnOne(context);
}

void AtomSystem::burst(int count)
{
	spawn(static_cast<size_t>(std::max(0, count)), context_);
}

void AtomSystem::applyForces(Atom &atom, float dt, const SimContext &context)
{
	const PhysicsConfig &physics = config_.physics;

	if (physics.gravity != 0.0f)
		atom.vel += step_.gravity;

	if (physics.turbulence > 0.0f) {
		const float scale = step_.turbulenceScale;
		const Vec2 flow =
			noise::flow(atom.pos.x / scale, atom.pos.y / scale,
				    static_cast<float>(context.time * physics.turbulenceSpeed) + atom.randomA);
		atom.vel += flow * (physics.turbulence * dt);
	}

	if (physics.drag > 0.0f)
		atom.vel *= step_.damping;

	for (const std::unique_ptr<Behavior> &behavior : behaviors_)
		behavior->apply(atom, dt, context);
}

void AtomSystem::applyEndpoint(Atom &atom, float dt)
{
	if (!hasEndpointTarget_)
		return;

	const EndpointConfig &endpoint = config_.physics.endpoint;
	const Vec2 target = endpointFor(atom);
	const Vec2 delta = target - atom.pos;
	const float distance = delta.length();

	if (arrivalMode_ == ArrivalMode::Arrive) {
		// Blend towards the target so the atom lands exactly as its life runs out.
		const float remaining = std::max(1e-3f, atom.life - atom.age);
		const float blend = saturate(dt / remaining * std::max(0.0f, endpoint.strength));
		atom.pos = lerp(atom.pos, target, blend);
	} else if (arrivalMode_ == ArrivalMode::Orbit) {
		if (distance > 1e-3f) {
			const Vec2 radial = delta * (1.0f / distance);
			const Vec2 tangent{-radial.y, radial.x};
			atom.vel += tangent * (kAttractScale * endpoint.strength * dt);
			atom.vel += radial * (kAttractScale * 0.25f * endpoint.strength * dt);
		}
	} else {
		if (distance > 1e-3f)
			atom.vel += delta * (1.0f / distance) * (kAttractScale * endpoint.strength * dt);
	}

	if (endpoint.killOnArrival && distance <= endpoint.arriveRadius)
		atom.expired = true;
}

void AtomSystem::recordTrail(Atom &atom, float dt)
{
	if (atom.trail >= trails_.size())
		return;

	const AtomLayer &layer = config_.design.layers[atom.layer];
	TrailHistory &history = trails_[atom.trail];
	if (atom.teleported) {
		history.clear();
		history.push(atom.pos);
	}

	const int segments = std::max(2, std::min<int>(layer.trail.segments, static_cast<int>(kMaxTrailPoints)));
	const float interval = std::max(1.0f / 240.0f, layer.trail.length / static_cast<float>(segments));

	history.sampleTimer += dt;
	while (history.sampleTimer >= interval) {
		history.sampleTimer -= interval;
		history.push(atom.pos);
	}
}

void AtomSystem::update(float dt, SimContext context)
{
	if (dt <= 0.0f)
		return;

	// Time scale is a render-level trim, but it is the simulation that has to honour it.
	dt = std::min(dt, kMaxTimeStep) * std::max(0.0f, config_.render.timeScale);
	if (dt <= 0.0f)
		return;

	time_ += dt;

	context.width = width();
	context.height = height();
	context.time = time_;
	context_ = std::move(context);

	// The same for every atom this step, so worked out once rather than once per atom.
	const PhysicsConfig &physics = config_.physics;
	step_.gravity = angleToVector(physics.gravityAngle) * (physics.gravity * dt);
	// Exponential damping keeps the result frame-rate independent.
	step_.damping = std::exp(-physics.drag * dt);
	step_.turbulenceScale = std::max(1.0f, physics.turbulenceScale);

	hasEndpointTarget_ = endpoint_ && endpoint_->resolve(context_, config_.physics.endpoint, endpointTarget_);

	// Emission.
	if (emitting_) {
		const EmissionConfig &emission = config_.emission;
		if (emitsContinuously_) {
			spawnAccumulator_ += emission.rate * dt;
			const size_t due = static_cast<size_t>(spawnAccumulator_);
			if (due > 0) {
				spawnAccumulator_ -= static_cast<float>(due);
				spawn(due, context_);
			}
		}
		if (emitsBursts_) {
			burstTimer_ -= dt;
			if (burstTimer_ <= 0.0f) {
				burstTimer_ += std::max(0.05f, emission.burstInterval);
				spawn(static_cast<size_t>(std::max(0, emission.burstCount)), context_);
			}
		}
	}

	// Integration.
	for (size_t i = 0; i < atoms_.size();) {
		Atom &atom = atoms_[i];

		applyForces(atom, dt, context_);
		applyEndpoint(atom, dt);

		atom.pos += atom.vel * dt;
		atom.rotation += atom.rotationVelocity * dt;
		if (physics.alignToVelocity && atom.vel.lengthSquared() > 1e-4f)
			atom.rotation = rad2deg(std::atan2(atom.vel.y, atom.vel.x));

		atom.age += dt;

		if (atom.expired || atom.age >= atom.life) {
			retire(i);
			continue;
		}

		recordTrail(atom, dt);
		atom.teleported = false;
		++i;
	}
}

void AtomSystem::prewarm(const SimContext &context)
{
	const float duration =
		std::min(config_.physics.lifetime * 1.2f, static_cast<float>(kMaxPrewarmSteps) * kMaxTimeStep);
	const float step = std::max(kPrewarmStep, duration / static_cast<float>(kMaxPrewarmSteps));
	const int steps = std::max(1, static_cast<int>(duration / step));

	SimContext local = context;
	for (int i = 0; i < steps; ++i)
		update(step, local);
}

} // namespace atom
