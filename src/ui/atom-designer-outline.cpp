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

// The outline column: what the effect is made of, and adding to or removing from it.

namespace atom {
namespace ui {

using namespace designer;

QWidget *AtomDesignerDialog::buildOutlinePane()
{
	QWidget *pane = new QWidget(this);

	presetsButton_ = new QPushButton(text("Atom.Designer.Presets.Button"), pane);
	presetsButton_->setObjectName("atomPresetsButton");
	presetsButton_->setCheckable(true);
	presetsButton_->setAutoDefault(false);
	presetsButton_->setToolTip(text("Atom.Designer.Presets.Button.Tip"));
	presetsButton_->setMinimumHeight(presetsButton_->sizeHint().height() + 8);

	outline_ = new QTreeWidget(pane);
	outline_->setObjectName("atomOutline");
	outline_->setHeaderHidden(true);
	outline_->setColumnCount(2);
	outline_->setRootIsDecorated(false);
	outline_->setIndentation(14);
	outline_->setUniformRowHeights(false);
	outline_->setExpandsOnDoubleClick(false);
	outline_->setSelectionBehavior(QAbstractItemView::SelectRows);
	outline_->header()->setStretchLastSection(false);
	outline_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
	outline_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);

	QVBoxLayout *layout = new QVBoxLayout(pane);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->addWidget(presetsButton_);
	layout->addWidget(outline_, 1);

	connect(presetsButton_, &QPushButton::clicked, this, [this] { togglePresets(); });
	connect(outline_, &QTreeWidget::currentItemChanged, this, [this] { onOutlineSelectionChanged(); });
	connect(outline_, &QTreeWidget::itemClicked, this,
		[this](QTreeWidgetItem *item) { onOutlineItemClicked(item); });
	connect(outline_, &QTreeWidget::itemChanged, this,
		[this](QTreeWidgetItem *item) { onOutlineItemChanged(item); });

	return pane;
}

void AtomDesignerDialog::rebuildOutline()
{
	updating_ = true;
	outline_->clear();

	QFont headerFont = outline_->font();
	headerFont.setBold(true);
	headerFont.setPointSizeF(headerFont.pointSizeF() * 0.88);
	headerFont.setCapitalization(QFont::AllUppercase);

	QTreeWidgetItem *toSelect = nullptr;

	const auto addHeader = [&](const char *titleKey, const char *hintKey) {
		QTreeWidgetItem *header = new QTreeWidgetItem(outline_);
		header->setText(0, text(titleKey));
		header->setToolTip(0, text(hintKey));
		header->setFont(0, headerFont);
		header->setFlags(Qt::ItemIsEnabled);
		header->setFirstColumnSpanned(true);
		header->setData(0, kKindRole, static_cast<int>(Kind::None));
		header->setExpanded(true);
		return header;
	};
	const auto addRow = [&](QTreeWidgetItem *parent, const QString &label, Kind kind,
				const std::string &layerId = {}, const std::string &part = {}, int index = -1) {
		QTreeWidgetItem *row = new QTreeWidgetItem(parent);
		row->setText(0, label);
		row->setData(0, kKindRole, static_cast<int>(kind));
		row->setData(0, kLayerRole, QString::fromStdString(layerId));
		row->setData(0, kPartRole, QString::fromStdString(part));
		row->setData(0, kIndexRole, index);
		row->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
		if (kind == selection_.kind && layerId == selection_.layerId && part == selection_.part &&
		    index == selection_.index)
			toSelect = row;
		return row;
	};
	const auto addAction = [&](QTreeWidgetItem *parent, const char *labelKey, Kind kind) {
		QTreeWidgetItem *row = addRow(parent, QString("+  ") + text(labelKey), kind);
		QFont font = outline_->font();
		font.setItalic(true);
		row->setFont(0, font);
		row->setFirstColumnSpanned(true);
		return row;
	};
	const auto setChecked = [](QTreeWidgetItem *row, bool checked) {
		row->setFlags(row->flags() | Qt::ItemIsUserCheckable);
		row->setCheckState(0, checked ? Qt::Checked : Qt::Unchecked);
	};

	// Emitter.
	QTreeWidgetItem *emitter = addHeader("Atom.Designer.Group.Emitter", "Atom.Designer.Group.Emitter.Hint");
	{
		QTreeWidgetItem *row = addRow(emitter, text("Atom.Designer.Row.Emitter"), Kind::Emitter);
		const ModuleInfo *shape = EmitterShapeRegistry::instance().info(config_.emission.shapeId);
		row->setText(1, shape ? text(shape->label) : QString());
	}

	// Atoms: each kind, with everything that belongs to it underneath.
	QTreeWidgetItem *atoms = addHeader("Atom.Designer.Group.Atoms", "Atom.Designer.Group.Atoms.Hint");
	float totalWeight = 0.0f;
	for (const AtomLayer &layer : config_.design.layers)
		totalWeight += layer.enabled ? std::max(0.0f, layer.weight) : 0.0f;
	for (const AtomLayer &layer : config_.design.layers) {
		QTreeWidgetItem *row = addRow(atoms, QString::fromStdString(layer.name), Kind::Atom, layer.id);
		row->setIcon(0, chipPixmap(layerChipColor(layer), 12, true));
		setChecked(row, layer.enabled);
		if (layer.enabled && totalWeight > 0.0f) {
			const int share = static_cast<int>(std::max(0.0f, layer.weight) / totalWeight * 100.0f + 0.5f);
			row->setText(1, QString("%1%").arg(share));
		}
		for (const auto &part : atomParts()) {
			QTreeWidgetItem *child = addRow(row, text(part.second), Kind::Atom, layer.id, part.first);
			if (part.first == "trail") {
				const ModuleInfo *style = TrailRegistry::instance().info(layer.trail.styleId);
				child->setText(1, layer.trail.enabled ? (style ? text(style->label) : QString())
								      : text("Atom.Designer.Off"));
			}
		}
		// Only the kind being edited shows its parts; the rest stay one line each.
		row->setExpanded(selection_.kind == Kind::Atom && selection_.layerId == layer.id);
	}
	addAction(atoms, "Atom.Designer.Add.Atom", Kind::AddAtom);

	// Motion: shared by every kind of atom.
	QTreeWidgetItem *motion = addHeader("Atom.Designer.Group.Motion", "Atom.Designer.Group.Motion.Hint");
	addRow(motion, text("Atom.Designer.Row.Launch"), Kind::Launch);
	{
		QTreeWidgetItem *row = addRow(motion, text("Atom.Designer.Row.Destination"), Kind::Destination);
		const ModuleInfo *mode = EndpointRegistry::instance().info(config_.physics.endpoint.modeId);
		row->setText(1, mode ? text(mode->label) : QString());
	}
	for (size_t i = 0; i < config_.physics.extras.size(); ++i) {
		const BehaviorInstance &instance = config_.physics.extras[i];
		const ModuleInfo *info = BehaviorRegistry::instance().info(instance.id);
		QTreeWidgetItem *row = addRow(motion, info ? text(info->label) : QString::fromStdString(instance.id),
					      Kind::Force, {}, {}, static_cast<int>(i));
		setChecked(row, instance.enabled);
	}
	addAction(motion, "Atom.Designer.Add.Force", Kind::AddForce);

	// Reacts to: audio and waves driving settings.
	QTreeWidgetItem *reacts = addHeader("Atom.Designer.Group.Reacts", "Atom.Designer.Group.Reacts.Hint");
	{
		QTreeWidgetItem *row = addRow(reacts, text("Atom.Designer.Row.Audio"), Kind::Audio);
		row->setText(1, config_.audio.sourceName.empty() ? text("Atom.Designer.None")
								 : QString::fromStdString(config_.audio.sourceName));
	}
	if (!filter_)
		addRow(reacts, text("Atom.Designer.Row.Scene"), Kind::Scene);
	for (size_t i = 0; i < config_.modulation.size(); ++i) {
		QTreeWidgetItem *row =
			addRow(reacts, linkLabel(config_.modulation[i]), Kind::Link, {}, {}, static_cast<int>(i));
		row->setFirstColumnSpanned(true);
		setChecked(row, config_.modulation[i].enabled);
	}
	addAction(reacts, "Atom.Designer.Add.Link", Kind::AddLink);

	// Output.
	QTreeWidgetItem *output = addHeader("Atom.Designer.Group.Output", "Atom.Designer.Group.Output.Hint");
	addRow(output, text("Atom.Designer.Row.Output"), Kind::Output);

	if (!toSelect) {
		// The selection no longer exists (its layer or force was removed): fall back to the
		// first kind of atom, which always does.
		selection_ = Selection{};
		selection_.layerId = config_.design.layers.front().id;
		for (int i = 0; i < atoms->childCount(); ++i) {
			if (selectionOf(atoms->child(i)).layerId == selection_.layerId) {
				toSelect = atoms->child(i);
				toSelect->setExpanded(true);
				break;
			}
		}
	}
	if (toSelect)
		outline_->setCurrentItem(toSelect);

	updating_ = false;
}

void AtomDesignerDialog::select(const Selection &selection)
{
	selection_ = selection;
	rebuildOutline();
	rebuildInspector();
	refreshLifeTracks();
	refreshPreviewDecor();
}

void AtomDesignerDialog::onOutlineSelectionChanged()
{
	if (updating_)
		return;

	const Selection picked = selectionOf(outline_->currentItem());
	// Headers and the "+ Add" rows are not things to edit; clicking them leaves the selection be.
	if (picked.kind == Kind::None || picked.kind == Kind::AddAtom || picked.kind == Kind::AddForce ||
	    picked.kind == Kind::AddLink)
		return;

	const bool layerChanged = picked.layerId != selection_.layerId || picked.kind != selection_.kind;
	selection_ = picked;

	if (layerChanged) {
		// Open the parts of the kind of atom being edited and fold the others away.
		for (int i = 0; i < outline_->topLevelItemCount(); ++i) {
			QTreeWidgetItem *group = outline_->topLevelItem(i);
			for (int j = 0; j < group->childCount(); ++j) {
				QTreeWidgetItem *row = group->child(j);
				if (row->childCount() == 0)
					continue;
				row->setExpanded(selection_.kind == Kind::Atom &&
						 selectionOf(row).layerId == selection_.layerId);
			}
		}
	}

	rebuildInspector();
	refreshLifeTracks();
	refreshPreviewDecor();
}

void AtomDesignerDialog::onOutlineItemClicked(QTreeWidgetItem *item)
{
	switch (selectionOf(item).kind) {
	case Kind::AddAtom:
		addAtom();
		break;
	case Kind::AddForce:
		addForce(item);
		break;
	case Kind::AddLink:
		addLink();
		break;
	default:
		break;
	}
}

void AtomDesignerDialog::onOutlineItemChanged(QTreeWidgetItem *item)
{
	if (updating_ || !item)
		return;

	// The only thing a user can change on a row is its tick box.
	const Selection row = selectionOf(item);
	const bool enabled = item->checkState(0) == Qt::Checked;
	if (row.kind == Kind::Atom && row.part.empty()) {
		AtomLayer *layer = config_.design.findLayer(row.layerId);
		if (!layer || layer->enabled == enabled)
			return;
		layer->enabled = enabled;
	} else if (row.kind == Kind::Force && row.index >= 0 &&
		   row.index < static_cast<int>(config_.physics.extras.size())) {
		BehaviorInstance &instance = config_.physics.extras[static_cast<size_t>(row.index)];
		if (instance.enabled == enabled)
			return;
		instance.enabled = enabled;
	} else if (row.kind == Kind::Link && row.index >= 0 &&
		   row.index < static_cast<int>(config_.modulation.size())) {
		ModulationRoute &route = config_.modulation[static_cast<size_t>(row.index)];
		if (route.enabled == enabled)
			return;
		route.enabled = enabled;
	} else {
		return;
	}

	scheduleOutlineRebuild();
	scheduleInspectorRebuild();
	configChanged();
}

void AtomDesignerDialog::scheduleOutlineRebuild()
{
	if (outlineRebuildPending_)
		return;
	outlineRebuildPending_ = true;
	QTimer::singleShot(0, this, [this] {
		outlineRebuildPending_ = false;
		rebuildOutline();
	});
}

void AtomDesignerDialog::addAtom()
{
	AtomLayer layer;
	layer.id = makeLayerId();
	layer.name = text("Atom.Designer.NewAtomName").arg(config_.design.layers.size() + 1).toStdString();
	config_.design.layers.push_back(layer);

	Selection selection;
	selection.kind = Kind::Atom;
	selection.layerId = layer.id;
	configChanged();
	select(selection);
}

void AtomDesignerDialog::duplicateAtom()
{
	const AtomLayer *layer = currentLayer();
	if (!layer)
		return;
	AtomLayer copy = *layer;
	copy.id = makeLayerId();
	copy.name = text("Atom.Designer.CopyName").arg(QString::fromStdString(layer->name)).toStdString();
	config_.design.layers.push_back(copy);

	Selection selection;
	selection.kind = Kind::Atom;
	selection.layerId = copy.id;
	configChanged();
	select(selection);
}

void AtomDesignerDialog::removeAtom()
{
	const int index = currentLayerIndex();
	if (index < 0 || config_.design.layers.size() <= 1)
		return;
	config_.design.layers.erase(config_.design.layers.begin() + index);

	Selection selection;
	selection.kind = Kind::Atom;
	selection.layerId = config_.design.layers[static_cast<size_t>(std::max(0, index - 1))].id;
	configChanged();
	select(selection);
}

void AtomDesignerDialog::addForce(QTreeWidgetItem *anchor)
{
	QMenu menu(this);
	for (const auto &entry : registryEnumItems(registries::kBehavior))
		menu.addAction(text(entry.second))->setData(QString::fromStdString(entry.first));

	const QRect rect = anchor ? outline_->visualItemRect(anchor) : QRect();
	QAction *picked = menu.exec(outline_->viewport()->mapToGlobal(rect.bottomLeft()));
	if (!picked)
		return;

	BehaviorInstance instance;
	instance.id = picked->data().toString().toStdString();
	instance.params.applyDefaults(registrySchema(registries::kBehavior, instance.id));
	config_.physics.extras.push_back(std::move(instance));

	Selection selection;
	selection.kind = Kind::Force;
	selection.index = static_cast<int>(config_.physics.extras.size()) - 1;
	configChanged();
	select(selection);
}

void AtomDesignerDialog::removeForce()
{
	const int index = selection_.index;
	if (selection_.kind != Kind::Force || index < 0 || index >= static_cast<int>(config_.physics.extras.size()))
		return;
	config_.physics.extras.erase(config_.physics.extras.begin() + index);

	Selection selection;
	selection.kind = Kind::Launch;
	configChanged();
	select(selection);
}

void AtomDesignerDialog::addLink()
{
	ModulationRoute route;
	route.modulatorId = ModulatorRegistry::instance().defaultId();
	route.modulatorParams.applyDefaults(registrySchema(registries::kModulator, route.modulatorId));
	if (!modulationTargets().empty())
		route.target = modulationTargets().front().first;
	config_.modulation.push_back(std::move(route));

	Selection selection;
	selection.kind = Kind::Link;
	selection.index = static_cast<int>(config_.modulation.size()) - 1;
	configChanged();
	select(selection);
}

void AtomDesignerDialog::removeLink()
{
	const int index = selection_.index;
	if (selection_.kind != Kind::Link || index < 0 || index >= static_cast<int>(config_.modulation.size()))
		return;
	config_.modulation.erase(config_.modulation.begin() + index);

	Selection selection;
	selection.kind = Kind::Audio;
	configChanged();
	select(selection);
}

} // namespace ui
} // namespace atom
