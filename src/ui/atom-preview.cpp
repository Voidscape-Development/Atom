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

#include "atom-preview.hpp"

#include <QDateTime>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>

#include <obs-module.h>

#include <vector>

namespace atom {
namespace ui {

namespace {

/// Points sampled from the emitter shape to draw its outline.
constexpr int kShapeSamples = 260;

} // namespace

QImage renderAtomFrame(AtomRenderer &renderer, const AtomSystem &system, const QSize &size, const QColor &background)
{
	// Only ever called from the UI thread, so one buffer can be reused for every frame.
	static std::vector<uint8_t> pixels;
	const int width = std::max(1, size.width());
	const int height = std::max(1, size.height());
	const Color clear{background.redF(), background.greenF(), background.blueF(), 1.0f};

	if (!renderer.capture(system, static_cast<uint32_t>(width), static_cast<uint32_t>(height), clear, pixels)) {
		QImage blank(width, height, QImage::Format_RGB32);
		blank.fill(background);
		return blank;
	}
	return QImage(pixels.data(), width, height, width * 4, QImage::Format_RGBA8888).copy();
}

QImage renderPresetThumbnail(const EmitterConfig &config, const QSize &size, float warmup)
{
	AtomSystem system;
	system.configure(config);

	SimContext context;
	const float step = 1.0f / 60.0f;
	const int steps = std::max(1, static_cast<int>(warmup / step));
	for (int i = 0; i < steps; ++i)
		system.update(step, context);

	AtomRenderer renderer;
	return renderAtomFrame(renderer, system, size, QColor(24, 24, 28));
}

AtomPreview::AtomPreview(QWidget *parent) : QWidget(parent)
{
	setMinimumSize(240, 140);
	system_ = std::make_unique<AtomSystem>();

	connect(&timer_, &QTimer::timeout, this, &AtomPreview::tick);
	timer_.setInterval(16);
	lastTick_ = QDateTime::currentMSecsSinceEpoch();
}

AtomPreview::~AtomPreview() = default;

QSize AtomPreview::sizeHint() const
{
	return QSize(420, 240);
}

void AtomPreview::setConfig(const EmitterConfig &config)
{
	base_ = config;
	resampleShape();
	modulation_.setRoutes(config.modulation);
	system_->configure(config);
	update();
}

void AtomPreview::restart()
{
	system_->reset();
	update();
}

void AtomPreview::setPlaying(bool playing)
{
	playing_ = playing;
	lastTick_ = QDateTime::currentMSecsSinceEpoch();
}

void AtomPreview::setBackground(const QColor &color)
{
	background_ = color;
	update();
}

void AtomPreview::tick()
{
	const qint64 now = QDateTime::currentMSecsSinceEpoch();
	const float elapsed = static_cast<float>(now - lastTick_) / 1000.0f;
	lastTick_ = now;

	if (!playing_ || !isVisible())
		return;

	const float dt = std::min(elapsed, 0.05f);
	time_ += dt;

	ModContext modContext;
	modContext.time = time_;
	modContext.dt = dt;
	system_->updateValues([&](EmitterConfig &live) { return modulation_.applyInPlace(base_, modContext, live); });

	SimContext context;
	system_->update(dt, context);
	update();
}

void AtomPreview::showEvent(QShowEvent *event)
{
	QWidget::showEvent(event);
	// The timer only runs while there is something on screen to animate.
	lastTick_ = QDateTime::currentMSecsSinceEpoch();
	timer_.start();
}

void AtomPreview::hideEvent(QHideEvent *event)
{
	timer_.stop();
	QWidget::hideEvent(event);
}

void AtomPreview::setOverlay(Overlay overlay)
{
	overlay_ = overlay;
	setCursor(overlay == Overlay::Launch || overlay == Overlay::Target ? Qt::CrossCursor : Qt::ArrowCursor);
	update();
}

void AtomPreview::setHighlightLayer(int layer)
{
	renderer_.setHighlightLayer(layer);
	update();
}

void AtomPreview::setChecker(bool checker)
{
	checker_ = checker;
	update();
}

void AtomPreview::burst(int count)
{
	system_->burst(count);
	update();
}

void AtomPreview::resampleShape()
{
	shapeSamples_.clear();
	shapeCenter_ =
		Vec2{static_cast<float>(base_.emission.width) * 0.5f, static_cast<float>(base_.emission.height) * 0.5f};

	// The shape module itself says where atoms can appear, so any registered shape gets an
	// outline here without the preview knowing what it is.
	std::unique_ptr<EmitterShape> shape = EmitterShapeRegistry::instance().create(base_.emission.shapeId);
	if (!shape)
		return;
	ParamBag params = base_.emission.shapeParams;
	params.applyDefaults(EmitterShapeRegistry::instance().schemaFor(base_.emission.shapeId));
	shape->configure(params);

	SimContext context;
	context.width = static_cast<float>(base_.emission.width);
	context.height = static_cast<float>(base_.emission.height);

	Random random(0x5EEDu);
	Vec2 sum;
	shapeSamples_.reserve(kShapeSamples);
	for (int i = 0; i < kShapeSamples; ++i) {
		const Vec2 point = shape->sample(random, context).position;
		shapeSamples_.push_back(point);
		sum += point;
	}
	shapeCenter_ = sum * (1.0f / static_cast<float>(kShapeSamples));
}

void AtomPreview::mapping(float &scale, QPointF &offset) const
{
	// Must match renderAtomFrame(), which letterboxes the emitter surface into the widget.
	const float w = std::max(1.0f, system_->width());
	const float h = std::max(1.0f, system_->height());
	scale = std::min(static_cast<float>(width()) / w, static_cast<float>(height()) / h);
	offset = QPointF((static_cast<float>(width()) - w * scale) * 0.5f,
			 (static_cast<float>(height()) - h * scale) * 0.5f);
}

void AtomPreview::mousePressEvent(QMouseEvent *event)
{
	mouseMoveEvent(event);
}

void AtomPreview::mouseMoveEvent(QMouseEvent *event)
{
	if (!(event->buttons() & Qt::LeftButton))
		return;
	if (overlay_ != Overlay::Launch && overlay_ != Overlay::Target)
		return;

	float scale = 1.0f;
	QPointF offset;
	mapping(scale, offset);
	if (scale <= 0.0f)
		return;
	emit dragged((event->position() - offset) / scale);
}

void AtomPreview::paintOverlay(QPainter &painter)
{
	if (overlay_ == Overlay::None)
		return;

	float scale = 1.0f;
	QPointF offset;
	mapping(scale, offset);
	const auto toWidget = [&](const Vec2 &p) {
		return QPointF(p.x * scale, p.y * scale) + offset;
	};

	const QColor accent = palette().color(QPalette::Highlight);
	painter.setRenderHint(QPainter::Antialiasing, true);

	// The emitter shape is context for every overlay: faint behind an arrow, bright on its own.
	QColor dot = accent.lighter(150);
	dot.setAlpha(overlay_ == Overlay::Shape ? 230 : 90);
	painter.setPen(Qt::NoPen);
	painter.setBrush(dot);
	for (const Vec2 &sample : shapeSamples_)
		painter.drawEllipse(toWidget(sample), 1.6, 1.6);

	if (overlay_ == Overlay::Shape) {
		// The emitter surface itself, so its size on the canvas is visible too.
		QColor frame = accent.lighter(150);
		frame.setAlpha(120);
		painter.setBrush(Qt::NoBrush);
		painter.setPen(QPen(frame, 1.0, Qt::DashLine));
		painter.drawRect(
			QRectF(toWidget(Vec2{0.0f, 0.0f}), toWidget(Vec2{system_->width(), system_->height()})));
		return;
	}

	if (overlay_ == Overlay::Launch) {
		if (base_.emission.directionModeId != "angle")
			return;

		const QPointF origin = toWidget(shapeCenter_);
		const float length = std::max(60.0f, std::min(width(), height()) * 0.3f);
		const float angle = base_.physics.emitAngle;
		const float half = std::min(180.0f, base_.physics.emitSpread * 0.5f);

		// Spread, as a fan around the launch direction.
		QColor fan = accent;
		fan.setAlpha(60);
		painter.setPen(QPen(accent.lighter(150), 1.0, Qt::DashLine));
		painter.setBrush(fan);
		const QRectF arc(origin.x() - length, origin.y() - length, length * 2.0f, length * 2.0f);
		// Qt measures pie angles counter-clockwise from three o'clock, in sixteenths of a degree,
		// while emitter angles run clockwise because y points down.
		painter.drawPie(arc, static_cast<int>(-(angle + half) * 16.0f), static_cast<int>(half * 2.0f * 16.0f));

		const Vec2 direction = angleToVector(angle);
		const QPointF tip = origin + QPointF(direction.x, direction.y) * length;
		painter.setPen(QPen(Qt::white, 2.0, Qt::SolidLine, Qt::RoundCap));
		painter.drawLine(origin, tip);
		const Vec2 left = angleToVector(angle + 150.0f);
		const Vec2 right = angleToVector(angle - 150.0f);
		painter.drawLine(tip, tip + QPointF(left.x, left.y) * 12.0);
		painter.drawLine(tip, tip + QPointF(right.x, right.y) * 12.0);
		return;
	}

	if (overlay_ == Overlay::Target) {
		if (base_.physics.endpoint.modeId != "point")
			return;
		const QPointF target = toWidget(Vec2{base_.physics.endpoint.point.x * system_->width(),
						     base_.physics.endpoint.point.y * system_->height()});
		painter.setBrush(Qt::NoBrush);
		painter.setPen(QPen(Qt::white, 2.0));
		painter.drawEllipse(target, 9.0, 9.0);
		painter.drawLine(target - QPointF(15.0, 0.0), target + QPointF(15.0, 0.0));
		painter.drawLine(target - QPointF(0.0, 15.0), target + QPointF(0.0, 15.0));
	}
}

void AtomPreview::paintEvent(QPaintEvent *)
{
	QPainter painter(this);
	painter.drawImage(0, 0, renderAtomFrame(renderer_, *system_, size(), background_));

	if (checker_) {
		// Atoms were drawn over a flat backdrop; lay a faint grid on top so see-through areas
		// read as see-through without a second render path.
		QColor tile(255, 255, 255, 18);
		const int cell = 16;
		for (int y = 0; y < height(); y += cell) {
			for (int x = (y / cell) % 2 ? cell : 0; x < width(); x += cell * 2)
				painter.fillRect(x, y, cell, cell, tile);
		}
	}

	paintOverlay(painter);

	painter.setPen(QColor(200, 200, 210, 160));
	painter.drawText(rect().adjusted(8, 6, -8, -6), Qt::AlignTop | Qt::AlignRight,
			 QString::fromUtf8(obs_module_text("Atom.Designer.AtomCount")).arg(system_->count()));
}

} // namespace ui
} // namespace atom
