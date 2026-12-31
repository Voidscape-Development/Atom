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
#include "atom-designer-shared.hpp"

// The window itself: construction, the top bar, the preview column and presets.

namespace atom {
namespace ui {

using namespace designer;

AtomDesignerDialog::AtomDesignerDialog(obs_source_t *source, QWidget *parent) : QDialog(parent)
{
	registerBuiltinModules();

	weakSource_ = source ? obs_source_get_weak_source(source) : nullptr;
	filter_ = source && obs_source_get_type(source) == OBS_SOURCE_TYPE_FILTER;
	config_ = configOfSource(source);
	if (config_.design.layers.empty())
		config_.design = AtomDesign::defaultDesign();
	opened_ = config_;
	committed_ = config_;
	selection_.kind = Kind::Atom;
	selection_.layerId = config_.design.layers.front().id;

	setWindowFlags(windowFlags() | Qt::Window);
	resize(1320, 860);

	// Writing to the source serializes the whole configuration and makes the source rebuild
	// itself from it. Dragging a slider fires dozens of edits a second, so those are folded into
	// one write per interval; the preview, which is cheap to update, still follows every edit.
	applyTimer_ = new QTimer(this);
	applyTimer_->setSingleShot(true);
	applyTimer_->setInterval(kLiveApplyIntervalMs);
	connect(applyTimer_, &QTimer::timeout, this, [this] { applyToSource(); });

	checkpointTimer_ = new QTimer(this);
	checkpointTimer_->setSingleShot(true);
	checkpointTimer_->setInterval(kUndoMergeMs);
	connect(checkpointTimer_, &QTimer::timeout, this, [this] { checkpoint(); });

	QSplitter *columns = new QSplitter(Qt::Horizontal, this);
	columns->setChildrenCollapsible(false);
	columns->addWidget(buildOutlinePane());
	columns->addWidget(buildCenterPane());
	columns->addWidget(buildInspectorPane());
	columns->setStretchFactor(0, 0);
	columns->setStretchFactor(1, 1);
	columns->setStretchFactor(2, 0);
	columns->setSizes({270, 630, 420});

	QVBoxLayout *layout = new QVBoxLayout(this);
	layout->addWidget(buildTopBar());
	layout->addWidget(columns, 1);

	// Created last so it stacks above the columns it opens over.
	presetPanel_ = new PresetPanel(this);

	QShortcut *undoKey = new QShortcut(QKeySequence::Undo, this);
	connect(undoKey, &QShortcut::activated, this, [this] { undo(); });
	QShortcut *redoKey = new QShortcut(QKeySequence::Redo, this);
	connect(redoKey, &QShortcut::activated, this, [this] { redo(); });

	refreshEverything();
}

AtomDesignerDialog::~AtomDesignerDialog()
{
	// An edit made just before closing may still be waiting on the timer.
	if (applyTimer_ && applyTimer_->isActive())
		applyToSource();

	if (weakSource_)
		obs_weak_source_release(weakSource_);
}

obs_source_t *AtomDesignerDialog::acquireSource() const
{
	return weakSource_ ? obs_weak_source_get_source(weakSource_) : nullptr;
}

void AtomDesignerDialog::resizeEvent(QResizeEvent *event)
{
	QDialog::resizeEvent(event);
	if (presetPanel_ && presetPanel_->isVisible())
		placePresetPanel();
}

void AtomDesignerDialog::keyPressEvent(QKeyEvent *event)
{
	// Escape backs out of the preset pop-up; it never closes the designer, where a stray press
	// would otherwise throw the window away mid-edit.
	if (event->key() == Qt::Key_Escape) {
		if (presetPanel_ && presetPanel_->isVisible())
			presetPanel_->cancel();
		event->accept();
		return;
	}
	// Return belongs to whichever field has focus, not to a default button.
	if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
		event->accept();
		return;
	}
	QDialog::keyPressEvent(event);
}

// ---------------------------------------------------------------------------------------------
// Layout
// ---------------------------------------------------------------------------------------------

QWidget *AtomDesignerDialog::buildTopBar()
{
	QWidget *bar = new QWidget(this);

	title_ = new QLabel(bar);
	QFont titleFont = title_->font();
	titleFont.setPointSizeF(titleFont.pointSizeF() * 1.25);
	titleFont.setBold(true);
	title_->setFont(titleFont);

	subtitle_ = new QLabel(bar);
	subtitle_->setEnabled(false);

	QVBoxLayout *names = new QVBoxLayout();
	names->setSpacing(0);
	names->addWidget(title_);
	names->addWidget(subtitle_);

	undoButton_ = new QPushButton(text("Atom.Designer.Undo"), bar);
	undoButton_->setObjectName("atomUndo");
	redoButton_ = new QPushButton(text("Atom.Designer.Redo"), bar);
	redoButton_->setObjectName("atomRedo");

	liveButton_ = new QPushButton(text("Atom.Designer.Live"), bar);
	liveButton_->setCheckable(true);
	liveButton_->setChecked(true);
	liveButton_->setToolTip(text("Atom.Designer.Live.Tip"));

	QPushButton *save = new QPushButton(text("Atom.Designer.SavePreset"), bar);
	QPushButton *done = new QPushButton(text("Atom.Designer.Done"), bar);
	done->setAutoDefault(false);

	QHBoxLayout *layout = new QHBoxLayout(bar);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->addLayout(names, 1);
	layout->addWidget(undoButton_);
	layout->addWidget(redoButton_);
	layout->addWidget(liveButton_);
	layout->addWidget(save);
	layout->addWidget(done);

	for (QPushButton *button : {undoButton_, redoButton_, liveButton_, save, done})
		button->setAutoDefault(false);

	connect(undoButton_, &QPushButton::clicked, this, [this] { undo(); });
	connect(redoButton_, &QPushButton::clicked, this, [this] { redo(); });
	connect(liveButton_, &QPushButton::toggled, this, [this](bool live) {
		// Turning it back on sends whatever was edited while it was off.
		if (live)
			applyToSource();
	});
	connect(save, &QPushButton::clicked, this, [this] { saveCurrentAsPreset(); });
	connect(done, &QPushButton::clicked, this, [this] {
		applyToSource();
		close();
	});

	return bar;
}

QWidget *AtomDesignerDialog::buildCenterPane()
{
	QWidget *pane = new QWidget(this);

	preview_ = new AtomPreview(pane);
	preview_->setObjectName("atomPreview");
	preview_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

	previewHint_ = new QLabel(pane);
	previewHint_->setWordWrap(true);

	QPushButton *pause = new QPushButton(text("Atom.Designer.Pause"), pane);
	pause->setCheckable(true);
	QPushButton *restart = new QPushButton(text("Atom.Designer.Restart"), pane);
	QPushButton *burst = new QPushButton(text("Atom.Designer.Burst"), pane);
	burst->setToolTip(text("Atom.Designer.Burst.Tip"));
	QCheckBox *checker = new QCheckBox(text("Atom.Designer.Checker"), pane);
	checker->setToolTip(text("Atom.Designer.Checker.Tip"));

	for (QPushButton *button : {pause, restart, burst})
		button->setAutoDefault(false);

	QHBoxLayout *transport = new QHBoxLayout();
	transport->addWidget(pause);
	transport->addWidget(restart);
	transport->addWidget(burst);
	transport->addStretch(1);
	transport->addWidget(checker);

	QVBoxLayout *layout = new QVBoxLayout(pane);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->addWidget(previewHint_);
	layout->addWidget(preview_, 1);
	layout->addLayout(transport);
	layout->addWidget(buildLifeTracks());

	connect(pause, &QPushButton::toggled, this, [this, pause](bool paused) {
		if (preview_)
			preview_->setPlaying(!paused);
		pause->setText(text(paused ? "Atom.Designer.Resume" : "Atom.Designer.Pause"));
	});
	connect(restart, &QPushButton::clicked, this, [this] {
		if (preview_)
			preview_->restart();
	});
	connect(burst, &QPushButton::clicked, this, [this] {
		if (preview_)
			preview_->burst(std::max(1, config_.emission.burstCount));
	});
	connect(checker, &QCheckBox::toggled, this, [this](bool on) {
		if (preview_)
			preview_->setChecker(on);
	});
	connect(preview_.data(), &AtomPreview::dragged, this,
		[this](const QPointF &position) { onPreviewDragged(position); });

	return pane;
}

QWidget *AtomDesignerDialog::buildLifeTracks()
{
	QFrame *panel = makeCard(this);
	panel->setObjectName("atomLifeTracks");

	lifeStack_ = new QStackedWidget(panel);

	// Page 0: the tracks of the selected kind of atom.
	QWidget *tracks = new QWidget(lifeStack_);

	lifeTitle_ = new QLabel(tracks);
	QFont bold = lifeTitle_->font();
	bold.setBold(true);
	lifeTitle_->setFont(bold);

	lifeGradient_ = new GradientEditor(tracks);
	lifeGradient_->setToolTip(text("Atom.Designer.GradientHint"));
	lifeColor_ = new ColorButton(tracks);
	lifeColorStack_ = new QStackedWidget(tracks);
	lifeColorStack_->addWidget(lifeGradient_);
	lifeColorStack_->addWidget(lifeColor_);
	lifeColorStack_->setFixedHeight(46);

	lifeSize_ = new CurveEditor(tracks);
	lifeSize_->setValueRange(0.0f, 3.0f);
	lifeSize_->setToolTip(text("Atom.Designer.CurveHint"));
	lifeSize_->setFixedHeight(72);

	lifeFade_ = new CurveEditor(tracks);
	lifeFade_->setValueRange(0.0f, 1.0f);
	lifeFade_->setToolTip(text("Atom.Designer.CurveHint"));
	lifeFade_->setFixedHeight(72);

	QLabel *start = new QLabel(text("Atom.Designer.Life.Start"), tracks);
	start->setEnabled(false);
	lifeEnd_ = new QLabel(tracks);
	lifeEnd_->setEnabled(false);
	lifeEnd_->setAlignment(Qt::AlignRight);
	QHBoxLayout *axis = new QHBoxLayout();
	axis->addWidget(start);
	axis->addStretch(1);
	axis->addWidget(lifeEnd_);

	QGridLayout *grid = new QGridLayout(tracks);
	grid->setContentsMargins(0, 0, 0, 0);
	grid->setColumnStretch(1, 1);
	grid->addWidget(lifeTitle_, 0, 0, 1, 2);
	grid->addWidget(makeCaption(text("Atom.Designer.Life.Caption"), tracks), 1, 0, 1, 2);
	grid->addWidget(new QLabel(text("Atom.Designer.Life.Color"), tracks), 2, 0);
	grid->addWidget(lifeColorStack_, 2, 1);
	grid->addWidget(new QLabel(text("Atom.Designer.Life.Size"), tracks), 3, 0);
	grid->addWidget(lifeSize_, 3, 1);
	grid->addWidget(new QLabel(text("Atom.Designer.Life.Opacity"), tracks), 4, 0);
	grid->addWidget(lifeFade_, 4, 1);
	grid->addLayout(axis, 5, 1);

	// Page 1: nothing per-atom is selected.
	lifeHint_ = new QLabel(lifeStack_);
	lifeHint_->setWordWrap(true);
	lifeHint_->setAlignment(Qt::AlignCenter);
	lifeHint_->setEnabled(false);

	lifeStack_->addWidget(tracks);
	lifeStack_->addWidget(lifeHint_);

	QVBoxLayout *layout = new QVBoxLayout(panel);
	layout->addWidget(lifeStack_);

	connect(lifeGradient_, &GradientEditor::gradientChanged, this, [this] {
		AtomLayer *layer = currentLayer();
		if (!layer || updating_)
			return;
		layer->color.gradient = lifeGradient_->gradient();
		configChanged();
	});
	connect(lifeColor_, &ColorButton::colorChanged, this, [this] {
		AtomLayer *layer = currentLayer();
		if (!layer || updating_)
			return;
		layer->color.color = lifeColor_->color();
		scheduleOutlineRebuild();
		scheduleInspectorRebuild();
		configChanged();
	});
	connect(lifeSize_, &CurveEditor::curveChanged, this, [this] {
		AtomLayer *layer = currentLayer();
		if (!layer || updating_)
			return;
		layer->size.overLife = lifeSize_->curve();
		configChanged();
	});
	connect(lifeFade_, &CurveEditor::curveChanged, this, [this] {
		AtomLayer *layer = currentLayer();
		if (!layer || updating_)
			return;
		// A built-in fade is shown as a curve; reshaping it turns it into the layer's own curve.
		if (layer->fade.pathId != "custom") {
			layer->fade.pathId = "custom";
			scheduleInspectorRebuild();
		}
		layer->fade.customCurve = lifeFade_->curve();
		configChanged();
	});

	return panel;
}

AtomDesignerDialog::Selection AtomDesignerDialog::selectionOf(QTreeWidgetItem *item) const
{
	Selection selection;
	selection.kind = Kind::None;
	if (!item)
		return selection;
	selection.kind = static_cast<Kind>(item->data(0, kKindRole).toInt());
	selection.layerId = item->data(0, kLayerRole).toString().toStdString();
	selection.part = item->data(0, kPartRole).toString().toStdString();
	selection.index = item->data(0, kIndexRole).toInt();
	return selection;
}

void AtomDesignerDialog::refreshLifeTracks()
{
	const AtomLayer *layer = selection_.kind == Kind::Atom ? currentLayer() : nullptr;
	if (!layer) {
		// With nothing per-atom selected the panel shrinks to a one-line pointer, and the
		// preview gets the room.
		lifeHint_->setText(text("Atom.Designer.Life.None"));
		lifeStack_->setCurrentIndex(1);
		lifeStack_->setMaximumHeight(lifeHint_->sizeHint().height() + 16);
		return;
	}

	updating_ = true;
	lifeStack_->setMaximumHeight(QWIDGETSIZE_MAX);
	lifeStack_->setCurrentIndex(0);
	lifeTitle_->setText(text("Atom.Designer.Life.Title").arg(QString::fromStdString(layer->name)));
	lifeEnd_->setText(text("Atom.Designer.Life.End").arg(static_cast<double>(config_.physics.lifetime), 0, 'g', 3));

	const bool solid = layer->color.modeId == "solid";
	lifeColorStack_->setCurrentIndex(solid ? 1 : 0);
	lifeGradient_->setGradient(layer->color.gradient);
	lifeColor_->setColor(layer->color.color);
	lifeSize_->setCurve(layer->size.overLife);

	if (layer->fade.pathId == "custom") {
		lifeFade_->setCurve(layer->fade.customCurve);
	} else {
		// Built-in fades are functions, not curves. Sample one so it can be seen on the same
		// axis as everything else, and reshaped into the layer's own curve by dragging it.
		Curve sampled;
		std::unique_ptr<FadePath> path = FadePathRegistry::instance().create(layer->fade.pathId);
		if (path) {
			path->configure(withDefaults(layer->fade.pathParams,
						     registrySchema(registries::kFadePath, layer->fade.pathId)));
			const Atom probe;
			for (int i = 0; i < kFadeSamples; ++i) {
				const float t = static_cast<float>(i) / static_cast<float>(kFadeSamples - 1);
				sampled.points.push_back({t, saturate(path->alpha(t, probe))});
			}
		} else {
			sampled = Curve::linear(1.0f, 0.0f);
		}
		lifeFade_->setCurve(sampled);
	}
	updating_ = false;
}

// ---------------------------------------------------------------------------------------------
// Structure edits
// ---------------------------------------------------------------------------------------------

AtomLayer *AtomDesignerDialog::currentLayer()
{
	if (selection_.kind != Kind::Atom)
		return nullptr;
	return config_.design.findLayer(selection_.layerId);
}

int AtomDesignerDialog::currentLayerIndex()
{
	if (selection_.kind != Kind::Atom)
		return -1;
	for (size_t i = 0; i < config_.design.layers.size(); ++i) {
		if (config_.design.layers[i].id == selection_.layerId)
			return static_cast<int>(i);
	}
	return -1;
}

void AtomDesignerDialog::refreshEverything()
{
	rebuildOutline();
	rebuildInspector();
	refreshLifeTracks();
	refreshPreview();
	refreshPreviewDecor();
	refreshTitles();
}

void AtomDesignerDialog::refreshTitles()
{
	SourceHold hold(weakSource_);
	const char *sourceName = hold ? obs_source_get_name(hold.source) : nullptr;
	const QString name = QString::fromUtf8(sourceName ? sourceName : "");

	setWindowTitle(QString("%1 - %2").arg(text("Atom.Designer.Title"), name));
	title_->setText(name.isEmpty() ? text("Atom.Designer.Title") : name);

	// A design keeps the name of the preset it came from; any edit since then is worth saying.
	const QString design = QString::fromStdString(config_.design.name);
	subtitle_->setText(text(config_.design.presetId.empty() ? "Atom.Designer.Subtitle.Edited"
								: "Atom.Designer.Subtitle.Preset")
				   .arg(design));

	undoButton_->setEnabled(!undo_.empty() || checkpointTimer_->isActive());
	redoButton_->setEnabled(!redo_.empty());
}

void AtomDesignerDialog::refreshPreview()
{
	if (!preview_)
		return;

	EmitterConfig previewConfig = config_;
	previewConfig.emission.randomSeed = true;
	preview_->setConfig(previewConfig);
}

void AtomDesignerDialog::refreshPreviewDecor()
{
	if (!preview_)
		return;

	AtomPreview::Overlay overlay = AtomPreview::Overlay::None;
	const char *hint = "Atom.Designer.Stage.Default";
	int highlight = -1;

	switch (selection_.kind) {
	case Kind::Atom:
		// With a single kind of atom there is nothing to tell apart.
		if (config_.design.layers.size() > 1) {
			highlight = currentLayerIndex();
			hint = "Atom.Designer.Stage.Atom";
		}
		break;
	case Kind::Emitter:
		overlay = AtomPreview::Overlay::Shape;
		hint = "Atom.Designer.Stage.Emitter";
		break;
	case Kind::Launch:
		overlay = AtomPreview::Overlay::Launch;
		hint = config_.emission.directionModeId == "angle" ? "Atom.Designer.Stage.Launch"
								   : "Atom.Designer.Stage.LaunchOther";
		break;
	case Kind::Destination:
		overlay = AtomPreview::Overlay::Target;
		hint = config_.physics.endpoint.modeId == "point" ? "Atom.Designer.Stage.Destination"
								  : "Atom.Designer.Stage.Default";
		break;
	default:
		break;
	}

	preview_->setOverlay(overlay);
	preview_->setHighlightLayer(highlight);

	QString message = text(hint);
	if (selection_.kind == Kind::Atom && highlight >= 0) {
		if (const AtomLayer *layer = currentLayer())
			message = message.arg(QString::fromStdString(layer->name));
	}
	previewHint_->setText(message);
}

void AtomDesignerDialog::onPreviewDragged(const QPointF &position)
{
	if (!preview_)
		return;

	if (selection_.kind == Kind::Launch) {
		if (config_.emission.directionModeId != "angle")
			return;
		// Aim from the middle of the emitter shape towards the pointer.
		const QPointF delta = position - preview_->shapeCenter();
		if (delta.manhattanLength() < 2.0)
			return;
		const float angle = rad2deg(std::atan2(static_cast<float>(delta.y()), static_cast<float>(delta.x())));
		config_.physics.emitAngle = std::round(angle);
	} else if (selection_.kind == Kind::Destination) {
		if (config_.physics.endpoint.modeId != "point")
			return;
		const float width = std::max(1.0f, static_cast<float>(config_.emission.width));
		const float height = std::max(1.0f, static_cast<float>(config_.emission.height));
		config_.physics.endpoint.point = Vec2{saturate(static_cast<float>(position.x()) / width),
						      saturate(static_cast<float>(position.y()) / height)};
	} else {
		return;
	}

	// The sliders show the same value the drag just changed.
	scheduleInspectorRebuild();
	configChanged();
}

void AtomDesignerDialog::placePresetPanel()
{
	// Under its button, over the outline, and only as far into the preview as it needs.
	const QPoint anchor = presetsButton_->mapTo(this, QPoint(0, presetsButton_->height() + 4));
	const int width = std::min(560, this->width() - anchor.x() - 12);
	const int height = std::min(520, this->height() - anchor.y() - 12);
	presetPanel_->setGeometry(anchor.x(), anchor.y(), std::max(280, width), std::max(240, height));
}

void AtomDesignerDialog::togglePresets()
{
	if (presetPanel_->isVisible()) {
		presetPanel_->cancel();
		return;
	}

	PresetPanel::Callbacks callbacks;
	callbacks.preview = [this](const EmitterConfig *candidate) {
		if (!preview_)
			return;
		if (!candidate) {
			refreshPreview();
			refreshPreviewDecor();
			return;
		}
		// Presets describe a look and its motion, not a canvas size: keep whatever the source is.
		EmitterConfig shown = *candidate;
		shown.emission.width = config_.emission.width;
		shown.emission.height = config_.emission.height;
		shown.emission.randomSeed = true;
		preview_->setOverlay(AtomPreview::Overlay::None);
		preview_->setHighlightLayer(-1);
		preview_->setConfig(shown);
		preview_->restart();
		previewHint_->setText(text("Atom.Designer.Stage.Trying"));
	};
	callbacks.use = [this](const EmitterConfig &chosen, const std::string &presetId) {
		presetsButton_->setChecked(false);
		usePreset(chosen, presetId);
	};
	callbacks.cancelled = [this] {
		presetsButton_->setChecked(false);
		refreshPreview();
		refreshPreviewDecor();
	};

	presetsButton_->setChecked(true);
	placePresetPanel();
	presetPanel_->open(config_, opened_, std::move(callbacks));
}

void AtomDesignerDialog::usePreset(const EmitterConfig &chosen, const std::string &presetId)
{
	// One undo step takes the whole replacement back.
	checkpoint();
	undo_.push_back(config_);
	if (undo_.size() > kUndoLimit)
		undo_.erase(undo_.begin());
	redo_.clear();

	const uint32_t width = config_.emission.width;
	const uint32_t height = config_.emission.height;
	EmitterConfig next = chosen;
	next.emission.width = width;
	next.emission.height = height;
	// Reverting brings back whatever preset the opened effect was based on, if any.
	if (!presetId.empty())
		next.design.presetId = presetId;

	selection_ = Selection{};
	restore(next);
	if (preview_)
		preview_->restart();
}

void AtomDesignerDialog::saveCurrentAsPreset()
{
	bool ok = false;
	const QString name = QInputDialog::getText(this, text("Atom.Designer.SavePreset"),
						   text("Atom.Designer.PresetName"), QLineEdit::Normal,
						   QString::fromStdString(config_.design.name), &ok);
	if (!ok || name.trimmed().isEmpty())
		return;

	AtomPreset preset;
	preset.name = name.trimmed().toStdString();
	preset.id = "user_" + preset.name;
	preset.category = "user";
	preset.config = config_;
	preset.config.design.name = preset.name;
	preset.config.design.presetId = preset.id;

	std::string error;
	if (!PresetStore::instance().save(preset, &error)) {
		QMessageBox::warning(this, text("Atom.Designer.SavePreset"), QString::fromStdString(error));
		return;
	}

	// The effect being edited now is that preset, by name and by content.
	config_.design.name = preset.name;
	config_.design.presetId = preset.id;
	committed_ = config_;
	refreshTitles();
}

QStringList AtomDesignerDialog::audioSourceNames() const
{
	QStringList names;
	obs_enum_sources(
		[](void *param, obs_source_t *source) {
			QStringList *list = static_cast<QStringList *>(param);
			if ((obs_source_get_output_flags(source) & OBS_SOURCE_AUDIO) == 0)
				return true;
			const char *name = obs_source_get_name(source);
			if (name && *name)
				list->append(QString::fromUtf8(name));
			return true;
		},
		&names);
	names.sort(Qt::CaseInsensitive);
	return names;
}

QStringList AtomDesignerDialog::videoSourceNames() const
{
	QStringList names;
	obs_enum_sources(
		[](void *param, obs_source_t *source) {
			QStringList *list = static_cast<QStringList *>(param);
			if ((obs_source_get_output_flags(source) & OBS_SOURCE_VIDEO) == 0)
				return true;
			const char *name = obs_source_get_name(source);
			if (name && *name)
				list->append(QString::fromUtf8(name));
			return true;
		},
		&names);
	names.sort(Qt::CaseInsensitive);
	return names;
}

} // namespace ui
} // namespace atom
