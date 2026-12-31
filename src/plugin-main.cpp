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

#include "obs/atom-renderer.hpp"
#include "obs/atom-source.hpp"
#include "obs/atom-triggers.hpp"
#include "ui/atom-ui.hpp"
#include "atom-core/atom-registry.hpp"
#include "plugin-support.h"

#include <obs-module.h>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return obs_module_text("Atom.Description");
}

MODULE_EXPORT const char *obs_module_name(void)
{
	return "Atom";
}

bool obs_module_load(void)
{
	atom::registerBuiltinModules();
	atom::registerEmitterSource();

	obs_log(LOG_INFO, "Atom %s loaded", PLUGIN_VERSION);
	return true;
}

/// obs-websocket only takes vendor registrations once every module has loaded.
void obs_module_post_load(void)
{
	atom::registerTriggerApi();
}

void obs_module_unload(void)
{
	atom::ui::shutdown();

	// Textures and the shared effect belong to the graphics subsystem.
	obs_enter_graphics();
	atom::AtomRenderer::releaseGraphics();
	obs_leave_graphics();

	obs_log(LOG_INFO, "Atom unloaded");
}
