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

// The inspector column: the editors for whatever the outline has selected.

namespace atom {
namespace ui {

using namespace designer;

QWidget *AtomDesignerDialog::buildInspectorPane()
{
	QWidget *pane = new QWidget(this);

	// "You are editing": what the settings below belong to, and how far they reach.
	QFrame *header = makeCard(pane);
	header->setObjectName("atomInspectorHeader");

	QLabel *eyebrow = new QLabel(text("Atom.Designer.Editing"), header);
	eyebrow->setEnabled(false);

	headerChip_ = new QLabel(header);
	headerChip_->setFixedSize(16, 16);
	headerTitle_ = new QLabel(header);
	QFont titleFont = headerTitle_->font();
	titleFont.setPointSizeF(titleFont.pointSizeF() * 1.3);
	titleFont.setBold(true);
	headerTitle_->setFont(titleFont);
	headerTitle_->setWordWrap(true);

	QHBoxLayout *titleRow = new QHBoxLayout();
	titleRow->addWidget(headerChip_);
	titleRow->addWidget(headerTitle_, 1);

	headerScope_ = new QLabel(header);
	headerScope_->setWordWrap(true);

	headerActions_ = new QWidget(header);
	QHBoxLayout *actions = new QHBoxLayout(headerActions_);
	actions->setContentsMargins(0, 0, 0, 0);

	QVBoxLayout *headerLayout = new QVBoxLayout(header);
	headerLayout->addWidget(eyebrow);
	headerLayout->addLayout(titleRow);
	headerLayout->addWidget(headerScope_);
	headerLayout->addWidget(headerActions_);

	QWidget *content = new QWidget();
	inspectorLayout_ = new QVBoxLayout(content);
	inspectorLayout_->setContentsMargins(0, 0, 0, 0);
	sectionTarget_ = inspectorLayout_;

	inspectorScroll_ = new QScrollArea(pane);
	inspectorScroll_->setWidgetResizable(true);
	inspectorScroll_->setFrameShape(QFrame::NoFrame);
	inspectorScroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	inspectorScroll_->setWidget(content);

	QVBoxLayout *layout = new QVBoxLayout(pane);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->addWidget(header);
	layout->addWidget(inspectorScroll_, 1);

	return pane;
}

// ---------------------------------------------------------------------------------------------
// Outline
// ---------------------------------------------------------------------------------------------

void AtomDesignerDialog::scheduleInspectorRebuild()
{
	// Rebuilding destroys the editors, and the request usually comes from one of them, so it
	// waits until that signal has finished.
	if (inspectorRebuildPending_)
		return;
	inspectorRebuildPending_ = true;
	QTimer::singleShot(0, this, [this] {
		inspectorRebuildPending_ = false;
		// An edit rebuilds the same page, so keep the reader where they were instead of letting
		// the shrink-and-regrow (and focus moving off the destroyed editor) scroll it.
		QScrollBar *bar = inspectorScroll_->verticalScrollBar();
		const int scroll = bar->value();
		rebuildInspector();
		if (popupRebuild_)
			popupRebuild_();
		QTimer::singleShot(0, bar, [bar, scroll] { bar->setValue(scroll); });
	});
}

// ---------------------------------------------------------------------------------------------
// Inspector
// ---------------------------------------------------------------------------------------------

ParamEditor *AtomDesignerDialog::addSection(const QString &title, const ParamSchema &schema, const ParamBag &values,
					    SectionWriter write, const char *linkTable, const QStringList &sourceNames)
{
	if (schema.empty())
		return nullptr;

	QGroupBox *box = new QGroupBox(title);
	ParamEditor *editor = new ParamEditor(box);
	if (!sourceNames.isEmpty())
		editor->setSourceNames(sourceNames);

	const std::string table = linkTable ? linkTable : "";
	if (linkTable) {
		// Numeric emitter-wide settings can be driven by audio or a wave.
		QStringList linkable;
		QStringList linked;
		for (const ParamSpec &spec : schema) {
			if (spec.type != ParamType::Float && spec.type != ParamType::Int)
				continue;
			linkable.append(QString::fromStdString(spec.id));
			for (const ModulationRoute &route : config_.modulation) {
				if (route.target == table + "." + spec.id)
					linked.append(QString::fromStdString(spec.id));
			}
		}
		editor->setLinks(linkable, linked);
	}

	editor->setSchema(schema, values);

	QVBoxLayout *boxLayout = new QVBoxLayout(box);
	boxLayout->addWidget(editor);
	sectionTarget_->addWidget(box);

	connect(editor, &ParamEditor::valueChanged, this, [this, editor, write](const QString &id) {
		if (updating_)
			return;
		write(editor->values(), id.toStdString());
		configChanged();
	});
	connect(editor, &ParamEditor::linkRequested, this,
		[this, table](const QString &id) { requestLink(table + "." + id.toStdString()); });

	return editor;
}

void AtomDesignerDialog::addHeaderAction(const QString &label, std::function<void()> action)
{
	QPushButton *button = new QPushButton(label, headerActions_);
	button->setAutoDefault(false);
	headerActions_->layout()->addWidget(button);
	// Queued: the action usually rebuilds the header, button included.
	connect(button, &QPushButton::clicked, this, [action] { action(); }, Qt::QueuedConnection);
}

void AtomDesignerDialog::rebuildInspector()
{
	updating_ = true;
	clearLayout(inspectorLayout_);
	clearLayout(headerActions_->layout());
	sectionTarget_ = inspectorLayout_;

	switch (selection_.kind) {
	case Kind::Atom:
		if (AtomLayer *layer = currentLayer())
			buildAtomSections(*layer);
		break;
	case Kind::Emitter:
		buildEmitterSections();
		break;
	case Kind::Launch:
		buildLaunchSections();
		break;
	case Kind::Destination: {
		const ParamSchema schema = byGroup(schemaOf(physicsFields()), "endpoint");
		addSection(
			text("Atom.Designer.Row.Destination"), schema,
			bagSubset(toBag(config_.physics, physicsFields()), schema),
			[this](const ParamBag &bag, const std::string &id) {
				fromBag(config_.physics, bag, physicsFields());
				if (id == "endpoint_mode") {
					scheduleOutlineRebuild();
					refreshPreviewDecor();
				}
			},
			"physics", videoSourceNames());
		break;
	}
	case Kind::Force:
		buildForceSections();
		break;
	case Kind::Audio:
		addSection(
			text("Atom.Designer.Row.Audio"), schemaOf(audioFields()), toBag(config_.audio, audioFields()),
			[this](const ParamBag &bag, const std::string &id) {
				fromBag(config_.audio, bag, audioFields());
				if (id == "audio_source")
					scheduleOutlineRebuild();
			},
			nullptr, audioSourceNames());
		break;
	case Kind::Scene:
		addSection(text("Atom.Designer.Row.Scene"), schemaOf(sceneFields()),
			   toBag(config_.scene, sceneFields()), [this](const ParamBag &bag, const std::string &) {
				   fromBag(config_.scene, bag, sceneFields());
			   });
		break;
	case Kind::Link:
		addHeaderAction(text("Atom.Designer.Remove.Link"), [this] { removeLink(); });
		buildLinkSections(selection_.index, true);
		break;
	case Kind::Output: {
		const ParamSchema schema = schemaOf(renderFields());
		const ParamBag values = toBag(config_.render, renderFields());
		const SectionWriter write = [this](const ParamBag &bag, const std::string &) {
			fromBag(config_.render, bag, renderFields());
		};
		addSection(text("Atom.Designer.Section.GlowPass"), byGroup(schema, "bloom"),
			   bagSubset(values, byGroup(schema, "bloom")), write, "render");
		addSection(text("Atom.Designer.Section.Trims"), byGroup(schema, "global"),
			   bagSubset(values, byGroup(schema, "global")), write, "render");
		break;
	}
	default:
		break;
	}

	inspectorLayout_->addStretch(1);
	static_cast<QHBoxLayout *>(headerActions_->layout())->addStretch(1);
	updating_ = false;

	refreshHeader();
}

void AtomDesignerDialog::buildAtomSections(AtomLayer &layer)
{
	const ParamSchema all = schemaOf(layerFields());
	const ParamBag values = toBag(layer, layerFields());
	const std::string &part = selection_.part;
	const auto want = [&part](const char *id) {
		return part.empty() || part == id;
	};
	const auto section = [&](const std::string &titleKey, const ParamSchema &schema, const SectionWriter &write) {
		addSection(text(titleKey), schema, bagSubset(values, schema), write);
	};

	// Writes a value from one of the generated sections, then deals with the settings that
	// change what else is on screen.
	const SectionWriter writeLayer = [this](const ParamBag &bag, const std::string &id) {
		AtomLayer *target = currentLayer();
		if (!target)
			return;
		fromBag(*target, bag, layerFields());

		if (id == "sprite") {
			target->spriteParams.clear();
			target->spriteParams.applyDefaults(registrySchema(registries::kSprite, target->spriteId));
			scheduleInspectorRebuild();
		} else if (id == "trail_style") {
			target->trail.styleParams.clear();
			target->trail.styleParams.applyDefaults(
				registrySchema(registries::kTrail, target->trail.styleId));
			scheduleInspectorRebuild();
			scheduleOutlineRebuild();
		} else if (id == "trail_enabled") {
			scheduleInspectorRebuild();
			scheduleOutlineRebuild();
		} else if (id == "fade_path") {
			target->fade.pathParams.clear();
			target->fade.pathParams.applyDefaults(
				registrySchema(registries::kFadePath, target->fade.pathId));
			scheduleInspectorRebuild();
			refreshLifeTracks();
		} else if (id == "color_mode" || id == "color_color") {
			refreshLifeTracks();
			scheduleOutlineRebuild();
		} else if (id == "name" || id == "weight") {
			scheduleOutlineRebuild();
			refreshHeader();
		}
	};

	addHeaderAction(text("Atom.Designer.Duplicate.Atom"), [this] { duplicateAtom(); });
	if (config_.design.layers.size() > 1)
		addHeaderAction(text("Atom.Designer.Remove.Atom"), [this] { removeAtom(); });

	if (want("shape")) {
		// Behind / in front only means something when there is a filtered source to draw around.
		const ParamSchema shape = withoutIds(byGroup(all, "layer"), {"enabled"});
		section("Atom.Designer.Part.Shape", filter_ ? shape : withoutIds(shape, {"placement"}), writeLayer);
		addSection(text("Atom.Designer.SpriteOptions"), registrySchema(registries::kSprite, layer.spriteId),
			   withDefaults(layer.spriteParams, registrySchema(registries::kSprite, layer.spriteId)),
			   [this](const ParamBag &bag, const std::string &) {
				   if (AtomLayer *target = currentLayer())
					   target->spriteParams = bag;
			   });
		section("Atom.Designer.Page.Sheet", byGroup(all, "sheet"), writeLayer);
	}
	if (want("size"))
		section("Atom.Designer.Part.Size", withoutIds(byGroup(all, "size"), {"size_over_life"}), writeLayer);
	if (want("glow"))
		section("Atom.Designer.Part.Glow", byGroup(all, "bloom"), writeLayer);
	if (want("trail")) {
		section("Atom.Designer.Part.Trail", byGroup(all, "trail"), writeLayer);
		if (layer.trail.enabled) {
			const ParamSchema style = registrySchema(registries::kTrail, layer.trail.styleId);
			addSection(text("Atom.Designer.StyleOptions"), style,
				   withDefaults(layer.trail.styleParams, style),
				   [this](const ParamBag &bag, const std::string &) {
					   if (AtomLayer *target = currentLayer())
						   target->trail.styleParams = bag;
				   });
		}
	}
	if (want("life")) {
		// The gradient and the curves themselves are edited on the life tracks under the preview.
		section("Atom.Designer.Life.Color", withoutIds(byGroup(all, "color"), {"color_gradient"}), writeLayer);
		section("Atom.Designer.Life.Opacity", withoutIds(byGroup(all, "fade"), {"fade_curve"}), writeLayer);
		if (layer.fade.pathId != "custom") {
			const ParamSchema path = registrySchema(registries::kFadePath, layer.fade.pathId);
			addSection(text("Atom.Designer.StyleOptions"), path, withDefaults(layer.fade.pathParams, path),
				   [this](const ParamBag &bag, const std::string &) {
					   if (AtomLayer *target = currentLayer()) {
						   target->fade.pathParams = bag;
						   refreshLifeTracks();
					   }
				   });
		}
	}
	if (want("vary"))
		section("Atom.Designer.Part.Variation", byGroup(all, "offset"), writeLayer);
}

void AtomDesignerDialog::buildEmitterSections()
{
	const ParamSchema all = schemaOf(emissionFields());
	const ParamBag values = toBag(config_.emission, emissionFields());

	const SectionWriter write = [this](const ParamBag &bag, const std::string &id) {
		fromBag(config_.emission, bag, emissionFields());
		if (id == "shape") {
			config_.emission.shapeParams.clear();
			config_.emission.shapeParams.applyDefaults(
				registrySchema(registries::kEmitterShape, config_.emission.shapeId));
			scheduleInspectorRebuild();
			scheduleOutlineRebuild();
		}
	};

	const ParamSchema location = byGroup(all, "location");
	addSection(text("Atom.Designer.Section.Where"), location, bagSubset(values, location), write);

	const ParamSchema shape = registrySchema(registries::kEmitterShape, config_.emission.shapeId);
	addSection(text("Atom.Designer.ShapeOptions"), shape, withDefaults(config_.emission.shapeParams, shape),
		   [this](const ParamBag &bag, const std::string &) { config_.emission.shapeParams = bag; });

	const ParamSchema rate = byGroup(all, "rate");
	addSection(text("Atom.Designer.Section.HowMany"), rate, bagSubset(values, rate), write, "emission");

	const ParamSchema size = byGroup(all, "size");
	if (!filter_)
		addSection(text("Atom.Designer.Section.Canvas"), size, bagSubset(values, size), write);
}

void AtomDesignerDialog::buildLaunchSections()
{
	const ParamSchema all = schemaOf(physicsFields());
	const ParamBag values = toBag(config_.physics, physicsFields());

	const SectionWriter write = [this](const ParamBag &bag, const std::string &id) {
		fromBag(config_.physics, bag, physicsFields());
		if (id == "falloff") {
			config_.physics.falloffParams.clear();
			config_.physics.falloffParams.applyDefaults(
				registrySchema(registries::kFalloff, config_.physics.falloffId));
			scheduleInspectorRebuild();
		} else if (id == "lifetime") {
			refreshLifeTracks();
		}
	};

	const ParamSchema launch = withIds(all, {"speed", "emit_angle", "emit_spread"});
	addSection(text("Atom.Designer.Section.Launch"), launch, bagSubset(values, launch), write, "physics");

	const ParamSchema alive = withIds(all, {"gravity", "gravity_angle", "drag", "turbulence", "turbulence_scale",
						"turbulence_speed", "spin", "align_to_velocity"});
	addSection(text("Atom.Designer.Section.Alive"), alive, bagSubset(values, alive), write, "physics");

	const ParamSchema life = byGroup(all, "life");
	addSection(text("Atom.Designer.Page.Lifetime"), life, bagSubset(values, life), write, "physics");

	const ParamSchema falloff = registrySchema(registries::kFalloff, config_.physics.falloffId);
	addSection(text("Atom.Designer.FalloffOptions"), falloff, withDefaults(config_.physics.falloffParams, falloff),
		   [this](const ParamBag &bag, const std::string &) { config_.physics.falloffParams = bag; });
}

void AtomDesignerDialog::buildForceSections()
{
	const int index = selection_.index;
	if (index < 0 || index >= static_cast<int>(config_.physics.extras.size()))
		return;

	addHeaderAction(text("Atom.Designer.Remove.Force"), [this] { removeForce(); });

	const BehaviorInstance &instance = config_.physics.extras[static_cast<size_t>(index)];
	const ModuleInfo *info = BehaviorRegistry::instance().info(instance.id);
	const ParamSchema schema = registrySchema(registries::kBehavior, instance.id);
	addSection(info ? text(info->label) : QString::fromStdString(instance.id), schema,
		   withDefaults(instance.params, schema), [this, index](const ParamBag &bag, const std::string &) {
			   if (index < static_cast<int>(config_.physics.extras.size()))
				   config_.physics.extras[static_cast<size_t>(index)].params = bag;
		   });
}

void AtomDesignerDialog::buildLinkSections(int index, bool withTarget)
{
	if (index < 0 || index >= static_cast<int>(config_.modulation.size()))
		return;
	const ModulationRoute &route = config_.modulation[static_cast<size_t>(index)];

	// The outline already carries the on/off tick; a pop-up opened from a setting already knows
	// what it drives.
	ParamSchema schema = withoutIds(schemaOf(routeFields()), {"enabled"});
	if (!withTarget)
		schema = withoutIds(schema, {"target"});

	addSection(text("Atom.Designer.Section.LinkEffect"), schema, bagSubset(toBag(route, routeFields()), schema),
		   [this, index](const ParamBag &bag, const std::string &id) {
			   if (index >= static_cast<int>(config_.modulation.size()))
				   return;
			   ModulationRoute &target = config_.modulation[static_cast<size_t>(index)];
			   fromBag(target, bag, routeFields());
			   if (id == "modulator") {
				   target.modulatorParams.clear();
				   target.modulatorParams.applyDefaults(
					   registrySchema(registries::kModulator, target.modulatorId));
				   scheduleInspectorRebuild();
			   }
			   if (id == "modulator" || id == "target")
				   scheduleOutlineRebuild();
		   });

	const ParamSchema input = registrySchema(registries::kModulator, route.modulatorId);
	addSection(text("Atom.Designer.Section.LinkInput"), input, withDefaults(route.modulatorParams, input),
		   [this, index](const ParamBag &bag, const std::string &) {
			   if (index < static_cast<int>(config_.modulation.size()))
				   config_.modulation[static_cast<size_t>(index)].modulatorParams = bag;
		   });

	// Audio links are silent until the emitter is told what to listen to, so offer that here
	// rather than making it a separate trip.
	if (route.modulatorId == "audio") {
		const ParamSchema source = withIds(schemaOf(audioFields()), {"audio_source"});
		addSection(
			text("Atom.Designer.Row.Audio"), source, bagSubset(toBag(config_.audio, audioFields()), source),
			[this](const ParamBag &bag, const std::string &) {
				fromBag(config_.audio, bag, audioFields());
				scheduleOutlineRebuild();
			},
			nullptr, audioSourceNames());
	}
}

void AtomDesignerDialog::refreshHeader()
{
	QString title;
	QString scope;
	QColor chip = palette().color(QPalette::Mid);
	bool round = false;

	switch (selection_.kind) {
	case Kind::Atom:
		if (const AtomLayer *layer = currentLayer()) {
			title = QString::fromStdString(layer->name);
			for (const auto &part : atomParts()) {
				if (part.first == selection_.part)
					title += QString(" %1 %2").arg(QString(QChar(0x203A)), text(part.second));
			}
			float total = 0.0f;
			for (const AtomLayer &other : config_.design.layers)
				total += other.enabled ? std::max(0.0f, other.weight) : 0.0f;
			if (!layer->enabled) {
				scope = text("Atom.Designer.Scope.AtomOff").arg(QString::fromStdString(layer->name));
			} else if (config_.design.layers.size() == 1 || total <= 0.0f) {
				scope = text("Atom.Designer.Scope.AtomOnly").arg(QString::fromStdString(layer->name));
			} else {
				const int share =
					static_cast<int>(std::max(0.0f, layer->weight) / total * 100.0f + 0.5f);
				scope = text("Atom.Designer.Scope.Atom")
						.arg(QString::fromStdString(layer->name))
						.arg(share);
			}
			chip = layerChipColor(*layer);
			round = true;
		}
		break;
	case Kind::Emitter:
		title = text("Atom.Designer.Group.Emitter");
		scope = text("Atom.Designer.Scope.Emitter");
		break;
	case Kind::Launch:
		title = text("Atom.Designer.Row.Launch");
		scope = text("Atom.Designer.Scope.Launch");
		break;
	case Kind::Destination:
		title = text("Atom.Designer.Row.Destination");
		scope = text("Atom.Designer.Scope.Destination");
		break;
	case Kind::Force:
		if (selection_.index >= 0 && selection_.index < static_cast<int>(config_.physics.extras.size())) {
			const std::string &id = config_.physics.extras[static_cast<size_t>(selection_.index)].id;
			const ModuleInfo *info = BehaviorRegistry::instance().info(id);
			title = info ? text(info->label) : QString::fromStdString(id);
		}
		scope = text("Atom.Designer.Scope.Force");
		break;
	case Kind::Audio:
		title = text("Atom.Designer.Row.Audio");
		scope = text("Atom.Designer.Scope.Audio");
		break;
	case Kind::Scene:
		title = text("Atom.Designer.Row.Scene");
		scope = text("Atom.Designer.Scope.Scene");
		break;
	case Kind::Link:
		if (selection_.index >= 0 && selection_.index < static_cast<int>(config_.modulation.size()))
			title = linkLabel(config_.modulation[static_cast<size_t>(selection_.index)]);
		scope = text("Atom.Designer.Scope.Link");
		chip = palette().color(QPalette::Highlight);
		break;
	case Kind::Output:
		title = text("Atom.Designer.Row.Output");
		scope = text("Atom.Designer.Scope.Output");
		break;
	default:
		break;
	}

	headerTitle_->setText(title);
	headerScope_->setText(scope);
	headerChip_->setPixmap(chipPixmap(chip, 16, round));
}

// ---------------------------------------------------------------------------------------------
// Life tracks
// ---------------------------------------------------------------------------------------------

void AtomDesignerDialog::requestLink(const std::string &target)
{
	int index = -1;
	for (size_t i = 0; i < config_.modulation.size(); ++i) {
		if (config_.modulation[i].target == target) {
			index = static_cast<int>(i);
			break;
		}
	}

	if (index < 0) {
		ModulationRoute route;
		route.modulatorId = ModulatorRegistry::instance().defaultId();
		route.modulatorParams.applyDefaults(registrySchema(registries::kModulator, route.modulatorId));
		route.target = target;
		route.modeId = "add";
		// Start by doubling the value at full input, which is visible in any units. A setting
		// that sits at zero has nothing to double, so it gets a tenth of its slider instead.
		double base = 0.0;
		double minimum = 0.0;
		double maximum = 1.0;
		if (targetValue(config_, target, base) && std::abs(base) > 1e-6)
			route.amount = static_cast<float>(base);
		else if (targetRange(target, minimum, maximum))
			route.amount = static_cast<float>((maximum - minimum) * 0.1);
		config_.modulation.push_back(std::move(route));
		index = static_cast<int>(config_.modulation.size()) - 1;
		configChanged();
	}

	editLink(index);
}

void AtomDesignerDialog::editLink(int index)
{
	if (index < 0 || index >= static_cast<int>(config_.modulation.size()))
		return;
	const std::string target = config_.modulation[static_cast<size_t>(index)].target;
	const QString name = targetLabel(target);

	QDialog dialog(this);
	dialog.setObjectName("atomLinkDialog");
	dialog.setWindowTitle(text("Atom.Designer.Link.Title").arg(name));
	dialog.setMinimumWidth(440);

	QLabel *heading = new QLabel(text("Atom.Designer.Link.Title").arg(name), &dialog);
	QFont headingFont = heading->font();
	headingFont.setBold(true);
	headingFont.setPointSizeF(headingFont.pointSizeF() * 1.15);
	heading->setFont(headingFont);

	QWidget *body = new QWidget(&dialog);
	QVBoxLayout *bodyLayout = new QVBoxLayout(body);
	bodyLayout->setContentsMargins(0, 0, 0, 0);

	QLabel *range = new QLabel(&dialog);
	range->setWordWrap(true);

	QPushButton *stop = new QPushButton(text("Atom.Designer.Link.Stop").arg(name), &dialog);
	QPushButton *done = new QPushButton(text("Atom.Designer.Done"), &dialog);
	stop->setAutoDefault(false);
	QHBoxLayout *buttons = new QHBoxLayout();
	buttons->addWidget(stop);
	buttons->addStretch(1);
	buttons->addWidget(done);

	QVBoxLayout *layout = new QVBoxLayout(&dialog);
	layout->addWidget(heading);
	layout->addWidget(makeCaption(text("Atom.Designer.Link.Caption"), &dialog));
	layout->addWidget(body);
	layout->addWidget(range);
	layout->addLayout(buttons);

	// Says, in the setting's own units, how far the link will move it.
	popupChanged_ = [this, index, target, name, range] {
		double base = 0.0;
		if (index >= static_cast<int>(config_.modulation.size()) || !targetValue(config_, target, base)) {
			range->clear();
			return;
		}
		const ModulationRoute &route = config_.modulation[static_cast<size_t>(index)];
		double peak = base + route.amount;
		if (route.modeId == "multiply")
			peak = base * route.amount;
		else if (route.modeId == "replace")
			peak = route.amount;
		range->setText(text("Atom.Designer.Link.Range")
				       .arg(name)
				       .arg(std::min(base, peak), 0, 'g', 4)
				       .arg(std::max(base, peak), 0, 'g', 4));
	};
	popupRebuild_ = [this, index, bodyLayout] {
		const bool wasUpdating = updating_;
		updating_ = true;
		clearLayout(bodyLayout);
		sectionTarget_ = bodyLayout;
		buildLinkSections(index, false);
		sectionTarget_ = inspectorLayout_;
		updating_ = wasUpdating;
	};
	popupRebuild_();
	popupChanged_();

	bool removed = false;
	connect(stop, &QPushButton::clicked, &dialog, [&] {
		removed = true;
		dialog.accept();
	});
	connect(done, &QPushButton::clicked, &dialog, &QDialog::accept);
	dialog.exec();

	popupRebuild_ = nullptr;
	popupChanged_ = nullptr;

	if (removed && index < static_cast<int>(config_.modulation.size())) {
		config_.modulation.erase(config_.modulation.begin() + index);
		if (selection_.kind == Kind::Link)
			selection_ = Selection{};
		configChanged();
	}

	// The setting's link button and the outline's list of links both need to catch up.
	rebuildOutline();
	rebuildInspector();
}

// ---------------------------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------------------------

} // namespace ui
} // namespace atom
