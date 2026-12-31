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

// Edits on their way out: live apply to the source, undo, redo and reload.

namespace atom {
namespace ui {

using namespace designer;

void AtomDesignerDialog::configChanged()
{
	// The first edit after a pause opens a new undo step; the ones that follow closely join it.
	if (!checkpointTimer_->isActive()) {
		undo_.push_back(committed_);
		if (undo_.size() > kUndoLimit)
			undo_.erase(undo_.begin());
		redo_.clear();
	}
	checkpointTimer_->start();

	config_.design.presetId.clear();
	refreshPreview();
	refreshTitles();
	if (popupChanged_)
		popupChanged_();

	// Start only when idle: restarting on every edit would hold the write back for as long as
	// a slider keeps moving.
	if (liveButton_->isChecked() && !applyTimer_->isActive())
		applyTimer_->start();
}

void AtomDesignerDialog::applyToSource()
{
	applyTimer_->stop();

	SourceHold hold(weakSource_);
	if (!hold)
		return;
	applyConfigToSource(hold.source, config_);
}

void AtomDesignerDialog::checkpoint()
{
	checkpointTimer_->stop();
	committed_ = config_;
}

void AtomDesignerDialog::restore(const EmitterConfig &config)
{
	config_ = config;
	if (config_.design.layers.empty())
		config_.design = AtomDesign::defaultDesign();
	committed_ = config_;
	checkpointTimer_->stop();

	refreshEverything();
	if (liveButton_->isChecked())
		applyToSource();
}

void AtomDesignerDialog::undo()
{
	// An edit still inside its merge window is a step of its own as far as the user can tell.
	if (checkpointTimer_->isActive())
		checkpointTimer_->stop();
	else if (undo_.empty())
		return;
	if (undo_.empty())
		return;

	const EmitterConfig previous = undo_.back();
	undo_.pop_back();
	redo_.push_back(config_);
	restore(previous);
}

void AtomDesignerDialog::redo()
{
	if (redo_.empty())
		return;
	checkpoint();

	const EmitterConfig next = redo_.back();
	redo_.pop_back();
	undo_.push_back(config_);
	restore(next);
}

void AtomDesignerDialog::reloadFromSource()
{
	SourceHold hold(weakSource_);
	if (!hold)
		return;

	// Reloading discards unapplied edits, including one still waiting to be written.
	applyTimer_->stop();
	undo_.clear();
	redo_.clear();
	opened_ = configOfSource(hold.source);
	restore(opened_);
}

// ---------------------------------------------------------------------------------------------
// Presets
// ---------------------------------------------------------------------------------------------

} // namespace ui
} // namespace atom
