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

#include "atom-properties.hpp"
#include "atom-serialize.hpp"
#include "atom-source.hpp"
#include "atom-core/atom-registry.hpp"
#include "ui/atom-ui.hpp"

#include <string>

namespace atom {

namespace {

bool onOpenDesigner(obs_properties_t *props, obs_property_t *property, void *data)
{
	(void)props;
	(void)property;
	ui::openDesigner(static_cast<obs_source_t *>(data));
	return false;
}

bool onResetEmitter(obs_properties_t *props, obs_property_t *property, void *data)
{
	(void)props;
	(void)property;
	calldata_t none = {};
	proc_handler_call(obs_source_get_proc_handler(static_cast<obs_source_t *>(data)), "reset", &none);
	return false;
}

} // namespace

obs_properties_t *buildEmitterProperties(obs_source_t *self)
{
	obs_properties_t *props = obs_properties_create();

	// Emitters are edited in the designer: it is the only place that can show a gradient, a
	// curve or a live preview, and splitting the controls across two windows only invites the
	// two to disagree.
	obs_property_t *info =
		obs_properties_add_text(props, "designer_hint", obs_module_text("Atom.PropertiesHint"), OBS_TEXT_INFO);
	obs_property_set_enabled(info, false);

	obs_properties_add_button2(props, "open_designer", obs_module_text("Atom.OpenDesigner"), onOpenDesigner, self);
	obs_properties_add_button2(props, "reset_emitter", obs_module_text("Atom.ResetEmitter"), onResetEmitter, self);

	if (self && obs_source_get_type(self) == OBS_SOURCE_TYPE_FILTER)
		obs_properties_add_int_slider(props, "filter_margin", obs_module_text("Atom.Filter.Margin"), 0, 1024,
					      1);

	return props;
}

} // namespace atom
