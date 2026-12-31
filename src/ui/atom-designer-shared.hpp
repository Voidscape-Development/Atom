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

#include "atom-designer-dialog.hpp"
#include "atom-param-editor.hpp"
#include "atom-preset-panel.hpp"
#include "atom-preview.hpp"
#include "atom-value-editors.hpp"

#include "obs/atom-preset-store.hpp"
#include "obs/atom-source.hpp"

#include "atom-core/atom-modules.hpp"
#include "atom-core/atom-modulation.hpp"
#include "atom-core/atom-registry.hpp"

#include <QCheckBox>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <obs-module.h>

#include <cmath>
#include <initializer_list>
#include <memory>

namespace atom {
namespace ui {

/// Helpers shared by the files that implement AtomDesignerDialog.
namespace designer {

/// How long live edits are gathered before being written to the source.
constexpr int kLiveApplyIntervalMs = 40;
/// Edits closer together than this fold into a single undo step.
constexpr int kUndoMergeMs = 700;
constexpr size_t kUndoLimit = 100;
/// Points used to show a built-in fade path as an editable curve.
constexpr int kFadeSamples = 9;

// Roles on outline rows.
constexpr int kKindRole = Qt::UserRole;
constexpr int kLayerRole = Qt::UserRole + 1;
constexpr int kPartRole = Qt::UserRole + 2;
constexpr int kIndexRole = Qt::UserRole + 3;

/// Strong reference to a weakly-held source for the duration of a scope.
struct SourceHold {
	obs_source_t *source = nullptr;

	explicit SourceHold(obs_weak_source_t *weak) : source(weak ? obs_weak_source_get_source(weak) : nullptr) {}
	~SourceHold()
	{
		if (source)
			obs_source_release(source);
	}

	explicit operator bool() const { return source != nullptr; }
};

inline QString text(const std::string &key)
{
	return QString::fromUtf8(obs_module_text(key.c_str()));
}

/// The parts of one kind of atom, in outline order, as {id, locale key}.
inline const std::vector<std::pair<std::string, std::string>> &atomParts()
{
	static const std::vector<std::pair<std::string, std::string>> parts = {
		{"shape", "Atom.Designer.Part.Shape"}, {"size", "Atom.Designer.Part.Size"},
		{"glow", "Atom.Designer.Part.Glow"},   {"trail", "Atom.Designer.Part.Trail"},
		{"life", "Atom.Designer.Part.Life"},   {"vary", "Atom.Designer.Part.Variation"},
	};
	return parts;
}

inline ParamSchema byGroup(const ParamSchema &schema, const std::string &group)
{
	ParamSchema filtered;
	for (const ParamSpec &spec : schema) {
		if (spec.group == group)
			filtered.push_back(spec);
	}
	return filtered;
}

inline bool listed(const std::string &id, std::initializer_list<const char *> ids)
{
	for (const char *candidate : ids) {
		if (id == candidate)
			return true;
	}
	return false;
}

inline ParamSchema withIds(const ParamSchema &schema, std::initializer_list<const char *> ids)
{
	ParamSchema filtered;
	for (const ParamSpec &spec : schema) {
		if (listed(spec.id, ids))
			filtered.push_back(spec);
	}
	return filtered;
}

inline ParamSchema withoutIds(const ParamSchema &schema, std::initializer_list<const char *> ids)
{
	ParamSchema filtered;
	for (const ParamSpec &spec : schema) {
		if (!listed(spec.id, ids))
			filtered.push_back(spec);
	}
	return filtered;
}

inline ParamBag bagSubset(const ParamBag &bag, const ParamSchema &schema)
{
	ParamBag subset;
	for (const ParamSpec &spec : schema) {
		if (const Value *value = bag.find(spec.id))
			subset.set(spec.id, *value);
	}
	return subset;
}

inline ParamBag withDefaults(ParamBag bag, const ParamSchema &schema)
{
	bag.applyDefaults(schema);
	return bag;
}

inline void clearLayout(QLayout *layout)
{
	while (QLayoutItem *item = layout->takeAt(0)) {
		// Sections are often rebuilt from inside one of their own signals, so the widgets are
		// only scheduled for deletion here.
		if (QWidget *widget = item->widget()) {
			widget->hide();
			widget->deleteLater();
		}
		delete item;
	}
}

/// A colour that stands for a kind of atom in the outline and the inspector header.
inline QColor layerChipColor(const AtomLayer &layer)
{
	Color color = layer.color.modeId == "solid" ? layer.color.color : layer.color.gradient.sample(0.3f);
	color.a = 1.0f;
	return toQColor(color);
}

inline QPixmap chipPixmap(const QColor &color, int size, bool round)
{
	QPixmap pixmap(size, size);
	pixmap.fill(Qt::transparent);
	QPainter painter(&pixmap);
	painter.setRenderHint(QPainter::Antialiasing, true);
	painter.setPen(QPen(QColor(0, 0, 0, 90), 1.0));
	painter.setBrush(color);
	const QRectF rect(0.5, 0.5, size - 1.0, size - 1.0);
	if (round)
		painter.drawEllipse(rect);
	else
		painter.drawRoundedRect(rect, 3.0, 3.0);
	return pixmap;
}

/// Display name of the setting a link drives, e.g. "Emission Rate".
inline QString targetLabel(const std::string &target)
{
	for (const auto &entry : modulationTargets()) {
		if (entry.first == target)
			return text(entry.second);
	}
	return QString::fromStdString(target);
}

inline QString linkLabel(const ModulationRoute &route)
{
	const ModuleInfo *info = ModulatorRegistry::instance().info(route.modulatorId);
	return text("Atom.Designer.Link.Label")
		.arg(info ? text(info->label) : QString::fromStdString(route.modulatorId), targetLabel(route.target));
}

/// Current value of a modulation target in `config`, and whether the target exists.
inline bool targetValue(const EmitterConfig &config, const std::string &target, double &value)
{
	const size_t dot = target.find('.');
	if (dot == std::string::npos)
		return false;
	const std::string table = target.substr(0, dot);
	const std::string id = target.substr(dot + 1);

	const auto read = [&](const ParamBag &bag) {
		const Value *found = bag.find(id);
		if (!found)
			return false;
		value = detail::asDouble(*found);
		return true;
	};
	if (table == "emission")
		return read(toBag(config.emission, emissionFields()));
	if (table == "physics")
		return read(toBag(config.physics, physicsFields()));
	return read(toBag(config.render, renderFields()));
}

/// Range of a modulation target's own slider, used to pick a sensible first amount for a link.
inline bool targetRange(const std::string &target, double &minimum, double &maximum)
{
	const size_t dot = target.find('.');
	if (dot == std::string::npos)
		return false;
	const std::string table = target.substr(0, dot);
	const std::string id = target.substr(dot + 1);
	const ParamSchema schema = table == "emission"  ? schemaOf(emissionFields())
				   : table == "physics" ? schemaOf(physicsFields())
							: schemaOf(renderFields());
	const ParamSpec *spec = findSpec(schema, id);
	if (!spec)
		return false;
	minimum = spec->min;
	maximum = spec->max;
	return true;
}

inline QFrame *makeCard(QWidget *parent)
{
	QFrame *card = new QFrame(parent);
	card->setFrameShape(QFrame::StyledPanel);
	return card;
}

inline QLabel *makeCaption(const QString &caption, QWidget *parent)
{
	QLabel *label = new QLabel(caption, parent);
	label->setWordWrap(true);
	label->setEnabled(false);
	return label;
}
} // namespace designer

} // namespace ui
} // namespace atom
