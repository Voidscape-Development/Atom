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

#include "atom-triggers.hpp"
#include "atom-source.hpp"
#include "plugin-support.h"

#include <obs-module.h>

#include <string>

namespace atom {

namespace {

/// Mirrors obs-websocket's vendor request callback signature.
using VendorRequestCallback = void (*)(obs_data_t *requestData, obs_data_t *responseData, void *privateData);

struct VendorRequestCallbackPair {
	VendorRequestCallback callback;
	void *privateData;
};

void *g_vendor = nullptr;

void finish(obs_data_t *responseData, bool ok)
{
	obs_data_set_bool(responseData, "ok", ok);
	if (!ok)
		obs_data_set_string(responseData, "error", "no such Atom Emitter or Atom Filter");
}

/// Calls one of the procedures an emitter registers on its own source (see registerTriggers() in
/// atom-source.cpp), addressed by source name and, for an Atom Filter, the filter's name on it.
/// The reference held for the call is what keeps the emitter alive while it runs.
bool call(obs_data_t *requestData, const char *procedure, calldata_t *data)
{
	obs_source_t *source = obs_get_source_by_name(obs_data_get_string(requestData, "source"));
	const char *filterName = obs_data_get_string(requestData, "filter");
	if (source && *filterName) {
		obs_source_t *filter = obs_source_get_filter_by_name(source, filterName);
		obs_source_release(source);
		source = filter;
	}

	const std::string id = source ? obs_source_get_unversioned_id(source) : "";
	const bool ok = (id == kEmitterSourceId || id == kFilterSourceId) &&
			proc_handler_call(obs_source_get_proc_handler(source), procedure, data);
	obs_source_release(source);
	return ok;
}

void onBurst(obs_data_t *requestData, obs_data_t *responseData, void *)
{
	calldata_t data = {};
	calldata_set_int(&data, "count", obs_data_get_int(requestData, "count"));
	finish(responseData, call(requestData, "burst", &data));
	calldata_free(&data);
}

void onReset(obs_data_t *requestData, obs_data_t *responseData, void *)
{
	calldata_t data = {};
	finish(responseData, call(requestData, "reset", &data));
	calldata_free(&data);
}

void onSetEmitting(obs_data_t *requestData, obs_data_t *responseData, void *)
{
	obs_data_set_default_bool(requestData, "emitting", true);
	calldata_t data = {};
	calldata_set_bool(&data, "enabled", obs_data_get_bool(requestData, "emitting"));
	finish(responseData, call(requestData, "set_emitting", &data));
	calldata_free(&data);
}

void onStatus(obs_data_t *requestData, obs_data_t *responseData, void *)
{
	calldata_t data = {};
	const bool ok = call(requestData, "get_status", &data);
	if (ok) {
		obs_data_set_int(responseData, "atoms", calldata_int(&data, "atoms"));
		obs_data_set_bool(responseData, "emitting", calldata_bool(&data, "emitting"));
	}
	finish(responseData, ok);
	calldata_free(&data);
}

/// obs-websocket publishes its vendor API through OBS' global proc handler, so this reaches it
/// without linking against obs-websocket or vendoring its header.
void *registerVendor(const char *name)
{
	proc_handler_t *handler = obs_get_proc_handler();
	if (!handler)
		return nullptr;

	calldata_t data = {};
	calldata_set_string(&data, "name", name);

	void *vendor = nullptr;
	if (proc_handler_call(handler, "obs_websocket_register_vendor", &data))
		vendor = calldata_ptr(&data, "vendor");

	calldata_free(&data);
	return vendor;
}

bool registerRequest(void *vendor, const char *type, VendorRequestCallback callback)
{
	proc_handler_t *handler = obs_get_proc_handler();
	if (!handler || !vendor)
		return false;

	VendorRequestCallbackPair pair{callback, nullptr};

	calldata_t data = {};
	calldata_set_ptr(&data, "vendor", vendor);
	calldata_set_string(&data, "type", type);
	calldata_set_ptr(&data, "callback", &pair);

	const bool ok = proc_handler_call(handler, "obs_websocket_vendor_register_request", &data);
	calldata_free(&data);
	return ok;
}

} // namespace

void registerTriggerApi()
{
	g_vendor = registerVendor("atom");
	if (!g_vendor) {
		obs_log(LOG_INFO, "obs-websocket not available; hotkeys and source procedures still work");
		return;
	}

	const bool ok = registerRequest(g_vendor, "burst", onBurst) & registerRequest(g_vendor, "reset", onReset) &
			registerRequest(g_vendor, "set_emitting", onSetEmitting) &
			registerRequest(g_vendor, "status", onStatus);

	if (ok)
		obs_log(LOG_INFO, "registered obs-websocket vendor 'atom'");
	else
		obs_log(LOG_WARNING, "obs-websocket vendor 'atom' registered with missing requests");
}

} // namespace atom
