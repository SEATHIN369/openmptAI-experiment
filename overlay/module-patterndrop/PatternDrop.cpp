/*
 * PatternDrop.cpp
 * ---------------
 * Purpose: OpenMPT functional module: dragging an instrument library entry
 *          (DLS / SoundFont) onto a pattern cell creates or replaces an
 *          instrument and writes a note, see MPTMOD_EVENT_DRAG_*.
 * Notes  : Built as an independent DLL without MFC; the host performs all
 *          document modifications through the callbacks in MptModHostV1.
 * Authors: OpenMPT Devs
 * The OpenMPT source code is released under the BSD license. Read LICENSE for more details.
 */

#include "../mptrack/ModuleApi.h"


static const MptModHostV1 *g_host = nullptr;


static bool HostIsUsable(const MptModHostV1 *host)
{
	return host != nullptr
		&& host->size >= sizeof(MptModHostV1)
		&& host->version == MPTMOD_ABI_VERSION
		&& host->create_instrument != nullptr
		&& host->extract_preset != nullptr;
}


static bool AcceptLibrary(const MptModDragEvent &ev)
{
	// Dropping onto the song's instrument list only adds an instrument; there is
	// no target cell. Full instrument slots reject the drop like the pattern path.
	return ev.kind == MPTMOD_DRAG_KIND_DLS_PRESET
		&& ev.bank < ev.num_banks
		&& ev.max_instruments != 0
		&& ev.num_instruments < ev.max_instruments;
}


static bool Accept(const MptModDragEvent &ev)
{
	if(ev.kind != MPTMOD_DRAG_KIND_DLS_PRESET)
	{
		return false;
	}
	if(ev.max_instruments == 0 || ev.num_channels == 0)
	{
		return false;
	}
	if(ev.bank >= ev.num_banks || ev.channel >= ev.num_channels)
	{
		return false;
	}
	// A new instrument is only needed when the cell does not already play one.
	if(ev.cell_instrument == 0 && ev.num_instruments >= ev.max_instruments)
	{
		return false;
	}
	return true;
}


extern "C" MPTMOD_EXPORT int32_t __cdecl MptModQueryInfo(MptModInfo *info)
{
	if(info == nullptr || info->size < sizeof(MptModInfo))
	{
		return 0;
	}
	info->abi_version = MPTMOD_ABI_VERSION;
	info->id = L"pattern-drop";
	info->name = L"\u97F3\u8272\u5305\u62D6\u653E";
	info->version = L"1.1";
	info->exe_min = L"1.33.00.27";
	info->exe_max = nullptr;
	return 1;
}


extern "C" MPTMOD_EXPORT int32_t __cdecl MptModInit(const MptModHostV1 *host)
{
	if(host == nullptr || host->size < sizeof(MptModHostV1) || host->version != MPTMOD_ABI_VERSION)
	{
		return 0;
	}
	g_host = host;
	return 1;
}


extern "C" MPTMOD_EXPORT void __cdecl MptModShutdown(void)
{
	g_host = nullptr;
}


extern "C" MPTMOD_EXPORT int32_t __cdecl MptModOnEvent(uint32_t event, const void *payload)
{
	const MptModDragEvent *ev = static_cast<const MptModDragEvent *>(payload);
	if(ev == nullptr || ev->size < sizeof(MptModDragEvent))
	{
		return 0;
	}
	const MptModHostV1 *host = ev->host != nullptr ? ev->host : g_host;
	if(!HostIsUsable(host))
	{
		return 0;
	}

	if(event == MPTMOD_EVENT_LIBRARY_QUERY)
	{
		return AcceptLibrary(*ev) ? 1 : 0;
	}
	if(event == MPTMOD_EVENT_LIBRARY_DROP)
	{
		if(!AcceptLibrary(*ev) || ev->rollback_instrument == nullptr)
		{
			return 0;
		}
		const int32_t instrument = host->create_instrument(host->ctx);
		if(instrument <= 0)
		{
			return 0;
		}
		if(host->extract_preset(host->ctx, static_cast<uint32_t>(instrument), ev->bank, ev->param))
			return 1;
		if(ev->rollback_instrument != nullptr)
			ev->rollback_instrument(host->ctx, static_cast<uint32_t>(instrument), 1);
		else
			return 0;
		return 0;
	}

	if(host->write_note == nullptr)
	{
		return 0;
	}
	if(event == MPTMOD_EVENT_DRAG_QUERY)
	{
		return Accept(*ev) ? 1 : 0;
	}
	if(event != MPTMOD_EVENT_DRAG_DROP || !Accept(*ev) || ev->rollback_instrument == nullptr)
	{
		return 0;
	}

	int32_t instrument = static_cast<int32_t>(ev->cell_instrument);
	const bool createdInstrument = instrument == 0;
	if(instrument == 0)
	{
		instrument = host->create_instrument(host->ctx);
		if(instrument <= 0)
		{
			if(host->log != nullptr)
			{
				host->log(host->ctx, L"pattern-drop: could not create an instrument");
			}
			return 0;
		}
	}
	if(!host->extract_preset(host->ctx, static_cast<uint32_t>(instrument), ev->bank, ev->param))
	{
		if(ev->rollback_instrument != nullptr)
			ev->rollback_instrument(host->ctx, static_cast<uint32_t>(instrument), createdInstrument ? 1 : 0);
		if(host->log != nullptr)
		{
			host->log(host->ctx, L"pattern-drop: loading the library instrument failed");
		}
		return 0;
	}
	if(!host->write_note(host->ctx, instrument))
	{
		if(ev->rollback_instrument != nullptr)
			ev->rollback_instrument(host->ctx, static_cast<uint32_t>(instrument), createdInstrument ? 1 : 0);
		if(host->log != nullptr)
		{
			host->log(host->ctx, L"pattern-drop: writing the note failed");
		}
		return 0;
	}
	return 1;
}
