/*
 * CrossDrag.cpp
 * -------------
 * Purpose: Functional module: cross-window / cross-process drag & drop payload
 *          policy. The host provides the OLE plumbing and the document
 *          primitives; this module decides that pattern data carries the
 *          instruments it references and restores them on the other side.
 * Notes  : Built as a standalone DLL without MFC or STL crossing the ABI.
 *          Wire format is documented in mptrack/ModuleApi.h.
 * Authors: OpenMPT Devs
 * The OpenMPT source code is released under the BSD license. Read LICENSE for more details.
 */


#include "../mptrack/ModuleApi.h"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

using uint8 = uint8_t;
using uint32 = uint32_t;
using int32 = int32_t;
using uint64 = uint64_t;


namespace
{

const MptModHostV1 *g_initHost = nullptr;

uint32 ReadU32(const uint8 *p)
{
	uint32 v = 0;
	std::memcpy(&v, p, 4);
	return v;
}

void WriteU32(uint8 *p, uint32 v)
{
	std::memcpy(p, &v, 4);
}

bool HostUsable(const MptModHostV2 *host)
{
	return host != nullptr && host->size >= sizeof(MptModHostV2) && host->version >= 2
	       && host->buffer_alloc != nullptr && host->buffer_free != nullptr
	       && host->instrument_serialize != nullptr && host->instrument_import != nullptr
	       && host->instrument_count != nullptr && host->notes_remap_instrument != nullptr
	       && host->instrument_rollback != nullptr;
}

int32 Passthrough(const MptModPayloadEvent *ev)
{
	MptModPayloadEvent *out = const_cast<MptModPayloadEvent *>(ev);
	const MptModHostV2 *host = ev->host;
	if(!HostUsable(host) || ev->input == nullptr)
		return 0;
	const uint32 size = ev->input_size != 0 ? ev->input_size : 1;
	uint8 *buffer = static_cast<uint8 *>(host->buffer_alloc(host->ctx, size));
	if(buffer == nullptr)
		return 0;
	if(ev->input_size != 0)
		std::memcpy(buffer, ev->input, ev->input_size);
	out->output = buffer;
	out->output_size = ev->input_size;
	return 1;
}

int32 ExportNotes(const MptModPayloadEvent *ev)
{
	MptModPayloadEvent *out = const_cast<MptModPayloadEvent *>(ev);
	const MptModHostV2 *host = ev->host;
	if(!HostUsable(host) || ev->input == nullptr || ev->input_size == 0
	   || host->used_instrument_count == nullptr || host->used_instrument_at == nullptr)
		return 0;

	void *ctx = host->ctx;
	const uint32 usedCount = host->used_instrument_count(ctx);

	std::vector<int32> instruments;
	std::vector<uint32> sizes;
	uint64 total = 8 + 4 + 4 + 4 + ev->input_size;
	for(uint32 i = 0; i < usedCount; i++)
	{
		const int32 instrument = host->used_instrument_at(ctx, i);
		if(instrument <= 0)
			continue;
		uint32 size = 0;
		if(!host->instrument_serialize(ctx, static_cast<uint32>(instrument), nullptr, 0, &size) || size == 0)
			continue;
		instruments.push_back(instrument);
		sizes.push_back(size);
		total += 8 + size;
	}
	if(total > 0xFFFFFFFFu)
		return 0;

	uint8 *buffer = static_cast<uint8 *>(host->buffer_alloc(ctx, static_cast<uint32>(total)));
	if(buffer == nullptr)
		return 0;
	uint8 *p = buffer;
	std::memcpy(p, MPTMOD_XDRAG_NOTES_MAGIC, 8);
	p += 8;
	WriteU32(p, MPTMOD_XDRAG_NOTES_VERSION);
	p += 4;
	WriteU32(p, static_cast<uint32>(instruments.size()));
	p += 4;
	for(size_t i = 0; i < instruments.size(); i++)
	{
		const uint32 size = sizes[i];
		WriteU32(p, static_cast<uint32>(instruments[i]));
		WriteU32(p + 4, size);
		p += 8;
		uint32 written = 0;
		if(!host->instrument_serialize(ctx, static_cast<uint32>(instruments[i]), p, size, &written) || written != size)
		{
			host->buffer_free(ctx, buffer);
			return 0;
		}
		p += size;
	}
	WriteU32(p, ev->input_size);
	p += 4;
	std::memcpy(p, ev->input, ev->input_size);

	out->output = buffer;
	out->output_size = static_cast<uint32>(total);
	return 1;
}

int32 ImportNotes(const MptModPayloadEvent *ev)
{
	MptModPayloadEvent *out = const_cast<MptModPayloadEvent *>(ev);
	const MptModHostV2 *host = ev->host;
	if(!HostUsable(host) || ev->input == nullptr || ev->input_size < 16)
		return 0;

	const uint8 *input = static_cast<const uint8 *>(ev->input);
	if(std::memcmp(input, MPTMOD_XDRAG_NOTES_MAGIC, 8) != 0 || ReadU32(input + 8) != MPTMOD_XDRAG_NOTES_VERSION)
		return 0;

	const uint32 count = ReadU32(input + 12);
	// Pattern clipboard instrument numbers use two decimal digits.
	if(count > 99)
		return 0;
	uint64 pos = 16;
	struct Entry
	{
		uint32 oldInstrument;
		uint32 size;
		const uint8 *data;
	};
	std::vector<Entry> entries;
	for(uint32 i = 0; i < count; i++)
	{
		if(pos + 8 > ev->input_size)
			return 0;
		Entry entry;
		entry.oldInstrument = ReadU32(input + pos);
		entry.size = ReadU32(input + pos + 4);
		pos += 8;
		if(entry.oldInstrument == 0 || entry.oldInstrument > 99 || entry.size == 0 || pos + entry.size > ev->input_size)
			return 0;
		for(const Entry &existing : entries)
			if(existing.oldInstrument == entry.oldInstrument)
				return 0;
		entry.data = input + pos;
		pos += entry.size;
		entries.push_back(entry);
	}
	if(pos + 4 > ev->input_size)
		return 0;
	const uint32 textSize = ReadU32(input + pos);
	pos += 4;
	if(pos + textSize != ev->input_size)
		return 0;
	const uint8 *text = input + pos;

	void *ctx = host->ctx;
	const uint32 existingCount = host->instrument_count(ctx);
	std::vector<std::pair<uint32, uint32>> remap;
	std::vector<uint32> imported;
	auto rollbackImported = [&]()
	{
		if(host->instrument_rollback == nullptr)
			return;
		for(auto it = imported.rbegin(); it != imported.rend(); ++it)
			host->instrument_rollback(ctx, *it);
	};
	for(const Entry &entry : entries)
	{
		int32 target = 0;
		// Reuse an identical instrument that is already present instead of adding a duplicate.
		for(uint32 ins = 1; ins <= existingCount && ins < 100; ins++)
		{
			uint32 needed = 0;
			if(!host->instrument_serialize(ctx, ins, nullptr, 0, &needed) || needed != entry.size)
				continue;
			uint8 *temp = static_cast<uint8 *>(host->buffer_alloc(ctx, needed));
			if(temp == nullptr)
				continue;
			uint32 written = 0;
			const bool same = host->instrument_serialize(ctx, ins, temp, needed, &written)
			                  && written == needed && std::memcmp(temp, entry.data, needed) == 0;
			host->buffer_free(ctx, temp);
			if(same)
			{
				target = static_cast<int32>(ins);
				break;
			}
		}
		if(target == 0)
		{
			target = host->instrument_import(ctx, entry.data, entry.size);
			if(target > 0)
				imported.push_back(static_cast<uint32>(target));
		}
		if(target <= 0 || target >= 100)
		{
			rollbackImported();
			return 0;
		}
		remap.push_back({entry.oldInstrument, static_cast<uint32>(target)});
	}

	uint8 *buffer = static_cast<uint8 *>(host->buffer_alloc(ctx, textSize != 0 ? textSize : 1));
	if(buffer == nullptr)
	{
		rollbackImported();
		return 0;
	}
	if(textSize != 0)
		std::memcpy(buffer, text, textSize);
	for(const auto &pair : remap)
		host->notes_remap_instrument(ctx, buffer, textSize, pair.first, pair.second);

	if(host->log != nullptr)
	{
		wchar_t message[128] = {};
		wsprintfW(message, L"CrossDrag: notes import instruments=%u remapped=%u",
		          static_cast<unsigned>(entries.size()), static_cast<unsigned>(remap.size()));
		host->log(ctx, message);
	}

	out->output = buffer;
	out->output_size = textSize;
	return 1;
}

}  // namespace


extern "C"
{

MPTMOD_EXPORT int32 __cdecl MptModQueryInfo(MptModInfo *info)
{
	if(info == nullptr || info->size < sizeof(MptModInfo))
		return 0;
	info->abi_version = MPTMOD_ABI_VERSION;
	info->id = L"cross-drag";
	info->name = L"\u8DE8\u5B9E\u4F8B\u62D6\u653E";
	info->version = L"1.0";
	info->exe_min = L"1.33.00.27";
	info->exe_max = nullptr;
	return 1;
}

MPTMOD_EXPORT int32 __cdecl MptModInit(const MptModHostV1 *host)
{
	g_initHost = host;
	return 1;
}

MPTMOD_EXPORT void __cdecl MptModShutdown(void)
{
	g_initHost = nullptr;
}

MPTMOD_EXPORT int32 __cdecl MptModOnEvent(uint32 event, const void *payload)
{
	if(payload == nullptr)
		return 0;
	const MptModPayloadEvent *ev = static_cast<const MptModPayloadEvent *>(payload);
	try
	{
		switch(event)
		{
		case MPTMOD_EVENT_XDRAG_QUERY:
			return (ev->kind == MPTMOD_XDRAG_KIND_INSTRUMENT || ev->kind == MPTMOD_XDRAG_KIND_NOTES) ? 1 : 0;
		case MPTMOD_EVENT_XDRAG_EXPORT:
			if(ev->kind == MPTMOD_XDRAG_KIND_INSTRUMENT)
				return Passthrough(ev);
			if(ev->kind == MPTMOD_XDRAG_KIND_NOTES)
				return ExportNotes(ev);
			return 0;
		case MPTMOD_EVENT_XDRAG_IMPORT:
			if(ev->kind == MPTMOD_XDRAG_KIND_INSTRUMENT)
				return Passthrough(ev);
			if(ev->kind == MPTMOD_XDRAG_KIND_NOTES)
				return ImportNotes(ev);
			return 0;
		default:
			return 0;
		}
	} catch(...)
	{
		return 0;
	}
}

}  // extern "C"
