/*
 * CrossModuleDrag.cpp
 * -------------------
 * Purpose: Drag & drop of instruments and pattern data between module windows,
 *          including windows of other OpenMPT processes.
 * Notes  : The payload is a self-contained blob (ITI data for instruments, the
 *          pattern clipboard text format for notes) so it also survives the
 *          process boundary. The clipboard format is intentionally custom so
 *          that other applications cannot accidentally consume it.
 * Authors: OpenMPT Devs
 * The OpenMPT source code is released under the BSD license. Read LICENSE for more details.
 */


#include "stdafx.h"
#include "CrossModuleDrag.h"

#include "Localization.h"
#include "Moddoc.h"
#include "ModuleHost.h"
#include "PatternClipboard.h"
#include "PatternCursor.h"
#include "Reporting.h"
#include "View_pat.h"
#include "../common/FileReader.h"
#include "../soundlib/AudioCriticalSection.h"
#include "../soundlib/mod_specifications.h"
#include "../soundlib/Sndfile.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <sstream>
#include <vector>

#include "mpt/io/io.hpp"
#include "mpt/io_file/inputfile.hpp"


OPENMPT_NAMESPACE_BEGIN

namespace CrossModuleDrag
{

namespace
{
constexpr char Magic[4] = {'O', 'M', 'C', 'D'};
constexpr uint32 Version = 1;

struct BlobHeader
{
	char magic[4];
	uint32 version;
	uint32 kind;
	uint32 size;
};

bool ParseBlob(const void *data, size_t length, Payload &payload)
{
	if(data == nullptr || length < sizeof(BlobHeader))
		return false;
	BlobHeader header;
	std::memcpy(&header, data, sizeof(header));
	if(std::memcmp(header.magic, Magic, sizeof(Magic)))
		return false;
	if(header.version != Version || header.size != length - sizeof(BlobHeader))
		return false;
	payload.kind = static_cast<Kind>(header.kind);
	payload.data.assign(static_cast<const char *>(data) + sizeof(BlobHeader), header.size);
	return !payload.data.empty();
}
}  // namespace


CLIPFORMAT Format()
{
	static const CLIPFORMAT format = static_cast<CLIPFORMAT>(::RegisterClipboardFormat(_T("OpenMPT Cross-Module Drag")));
	return format;
}


bool SerializeInstrument(const CSoundFile &sndFile, INSTRUMENTINDEX instr, std::string &out)
{
	out.clear();
	if(instr == INSTRUMENTINDEX_INVALID || instr > sndFile.GetNumInstruments() || sndFile.Instruments[instr] == nullptr)
		return false;

	std::ostringstream stream(std::ios::binary);
	{
		CriticalSection cs;
		if(!sndFile.SaveITIInstrument(instr, stream, mpt::PathString(), false, false))
			return false;
	}
	out = stream.str();
	return !out.empty();
}


bool SerializeInstrumentFile(const mpt::PathString &path, std::string &out)
{
	out.clear();
	mpt::IO::InputFile f(path, false);
	if(!f.IsValid())
		return false;
	std::istream &stream = f.GetStream();
	stream.seekg(0, std::ios::end);
	const std::streamoff size = stream.tellg();
	if(size <= 0 || static_cast<uint64>(size) > std::numeric_limits<uint32>::max())
		return false;
	stream.seekg(0, std::ios::beg);
	out.resize(static_cast<size_t>(size));
	const auto remaining = mpt::IO::ReadRaw(stream, mpt::as_span(reinterpret_cast<std::byte *>(out.data()), out.size()));
	if(remaining.size() != 0)
	{
		out.clear();
		return false;
	}
	return true;
}


INSTRUMENTINDEX ImportInstrument(CModDoc &modDoc, const std::string &data)
{
	CSoundFile &sndFile = modDoc.GetSoundFile();
	if(data.empty() || sndFile.GetModSpecifications().instrumentsMax == 0)
		return INSTRUMENTINDEX_INVALID;
	if(sndFile.GetNumInstruments() >= sndFile.GetModSpecifications().instrumentsMax)
	{
		Reporting::Error(Tr(_T("Cannot import instrument: The instrument limit for this module format has been reached.")));
		return INSTRUMENTINDEX_INVALID;
	}

	const INSTRUMENTINDEX ins = modDoc.InsertInstrument(SAMPLEINDEX_INVALID, INSTRUMENTINDEX_INVALID, true);
	if(ins == INSTRUMENTINDEX_INVALID)
		return INSTRUMENTINDEX_INVALID;

	bool imported = false;
	{
		std::vector<std::byte> bytes(data.size());
		std::memcpy(bytes.data(), data.data(), data.size());
		FileReader file(mpt::span<std::byte>(bytes.data(), bytes.size()));
		imported = sndFile.ReadInstrumentFromFile(ins, file, true);
	}
	if(!imported)
	{
		modDoc.GetInstrumentUndo().RollbackLastStructureAddition(ins);
		return INSTRUMENTINDEX_INVALID;
	}

	modDoc.SetModified();
	modDoc.UpdateAllViews(nullptr, InstrumentHint(ins).Info().Envelope().Names());
	return ins;
}


namespace
{
struct XDragContext
{
	CModDoc *modDoc = nullptr;
	const CSoundFile *sndFile = nullptr;
	std::vector<INSTRUMENTINDEX> used;
	std::vector<INSTRUMENTINDEX> imported;
};

void *XDragBufferAlloc(void * /*ctx*/, uint32 size)
{
	return std::malloc(size);
}

void XDragBufferFree(void * /*ctx*/, void *buffer)
{
	std::free(buffer);
}

int32 XDragInstrumentSerialize(void *ctx, uint32 instrument, void *buffer, uint32 capacity, uint32 *size)
{
	XDragContext &c = *static_cast<XDragContext *>(ctx);
	std::string data;
	if(c.sndFile == nullptr || !SerializeInstrument(*c.sndFile, static_cast<INSTRUMENTINDEX>(instrument), data))
		return 0;
	if(size != nullptr)
		*size = static_cast<uint32>(data.size());
	if(buffer == nullptr)
		return 1;
	if(capacity < data.size())
		return 0;
	std::memcpy(buffer, data.data(), data.size());
	return 1;
}

int32 XDragInstrumentImport(void *ctx, const void *data, uint32 size)
{
	XDragContext &c = *static_cast<XDragContext *>(ctx);
	if(c.modDoc == nullptr || data == nullptr || size == 0)
		return 0;
	const INSTRUMENTINDEX ins = ImportInstrument(*c.modDoc, std::string(static_cast<const char *>(data), size));
	if(ins != INSTRUMENTINDEX_INVALID)
		c.imported.push_back(ins);
	return ins == INSTRUMENTINDEX_INVALID ? 0 : static_cast<int32>(ins);
}

int32 XDragInstrumentRollback(void *ctx, uint32 instrument)
{
	XDragContext &c = *static_cast<XDragContext *>(ctx);
	if(c.modDoc == nullptr || c.imported.empty() || c.imported.back() != instrument)
		return 0;
	if(!c.modDoc->GetInstrumentUndo().RollbackLastStructureAddition(static_cast<INSTRUMENTINDEX>(instrument)))
		return 0;
	c.imported.pop_back();
	return 1;
}

uint32 XDragUsedCount(void *ctx)
{
	return static_cast<uint32>(static_cast<XDragContext *>(ctx)->used.size());
}

int32 XDragUsedAt(void *ctx, uint32 index)
{
	XDragContext &c = *static_cast<XDragContext *>(ctx);
	if(index >= c.used.size())
		return -1;
	return static_cast<int32>(c.used[index]);
}

uint32 XDragInstrumentCount(void *ctx)
{
	XDragContext &c = *static_cast<XDragContext *>(ctx);
	return c.sndFile != nullptr ? static_cast<uint32>(c.sndFile->GetNumInstruments()) : 0;
}

void XDragRemapInstrument(void * /*ctx*/, void *text, uint32 size, uint32 oldInstrument, uint32 newInstrument)
{
	if(text == nullptr || newInstrument >= 100)
		return;
	char *buf = static_cast<char *>(text);
	for(uint32 i = 0; i + 11 < size; i++)
	{
		if(buf[i] != '|')
			continue;
		const char hi = buf[i + 4], lo = buf[i + 5];
		if(hi >= '0' && hi <= '9' && lo >= '0' && lo <= '9')
		{
			const uint32 current = static_cast<uint32>((hi - '0') * 10 + (lo - '0'));
			if(current == oldInstrument)
			{
				buf[i + 4] = static_cast<char>('0' + newInstrument / 10);
				buf[i + 5] = static_cast<char>('0' + newInstrument % 10);
			}
		}
		i += 11;
	}
}

void FillXDragHost(MptModHostV2 &host, XDragContext &ctx)
{
	host.size = sizeof(host);
	host.version = 2;
	host.ctx = &ctx;
	host.buffer_alloc = &XDragBufferAlloc;
	host.buffer_free = &XDragBufferFree;
	host.instrument_serialize = &XDragInstrumentSerialize;
	host.instrument_import = &XDragInstrumentImport;
	host.used_instrument_count = &XDragUsedCount;
	host.used_instrument_at = &XDragUsedAt;
	host.instrument_count = &XDragInstrumentCount;
	host.notes_remap_instrument = &XDragRemapInstrument;
	host.instrument_rollback = &XDragInstrumentRollback;
}

bool DispatchXDrag(uint32 event, uint32 kind, const std::string &input, XDragContext &ctx, std::string &output)
{
	MptModHostV2 host{};
	FillXDragHost(host, ctx);
	MptModPayloadEvent ev{};
	ev.size = sizeof(ev);
	ev.kind = kind;
	ev.input = input.data();
	ev.input_size = static_cast<uint32>(input.size());
	ev.host = &host;
	const bool handled = ModuleHost::DispatchPayloadEvent(event, ev);
	if(!handled)
	{
		while(!ctx.imported.empty())
		{
			if(!XDragInstrumentRollback(&ctx, ctx.imported.back()))
				break;
		}
	}
	if(handled && ev.output != nullptr)
	{
		if(ev.output_size != 0)
			output.assign(static_cast<const char *>(ev.output), ev.output_size);
		std::free(const_cast<void *>(ev.output));
	}
	return handled;
}

std::vector<INSTRUMENTINDEX> UsedInstruments(const CSoundFile &sndFile, PATTERNINDEX pattern, const PatternRect &selection)
{
	std::vector<INSTRUMENTINDEX> used;
	if(sndFile.Patterns.IsValidPat(pattern))
	{
		const ROWINDEX startRow = selection.GetStartRow(), numRows = selection.GetNumRows();
		const CHANNELINDEX startChan = selection.GetStartChannel(), numChans = selection.GetNumChannels();
		for(ROWINDEX row = 0; row < numRows; row++)
		{
			if(row + startRow >= sndFile.Patterns[pattern].GetNumRows())
				break;
			const ModCommand *m = sndFile.Patterns[pattern].GetpModCommand(row + startRow, startChan);
			for(CHANNELINDEX chn = 0; chn < numChans; chn++, m++)
			{
				if(m->instr != 0 && std::find(used.begin(), used.end(), m->instr) == used.end())
					used.push_back(m->instr);
			}
		}
	}
	std::sort(used.begin(), used.end());
	return used;
}
}  // namespace


std::string SerializeNotes(const CSoundFile &sndFile, PATTERNINDEX pattern, const PatternRect &selection)
{
	const std::string text = PatternClipboard::ExportSelection(sndFile, pattern, selection);
	if(text.empty())
		return {};

	// Bundling the referenced instruments into the payload is a module policy;
	// without a module providing it there is no cross-window drag at all.
	XDragContext ctx;
	ctx.sndFile = &sndFile;
	ctx.used = UsedInstruments(sndFile, pattern, selection);
	std::string payload;
	if(!DispatchXDrag(MPTMOD_EVENT_XDRAG_EXPORT, MPTMOD_XDRAG_KIND_NOTES, text, ctx, payload))
		return {};
	return payload;
}


std::string ImportNotes(CModDoc &modDoc, const std::string &payload)
{
	XDragContext ctx;
	ctx.modDoc = &modDoc;
	ctx.sndFile = &modDoc.GetSoundFile();
	std::string text;
	if(!DispatchXDrag(MPTMOD_EVENT_XDRAG_IMPORT, MPTMOD_XDRAG_KIND_NOTES, payload, ctx, text))
		return payload;
	return text;
}


bool PayloadSupported(Kind kind)
{
	if(kind == Kind::None)
		return false;
	MptModPayloadEvent ev{};
	ev.size = sizeof(ev);
	ev.kind = (kind == Kind::Instrument) ? MPTMOD_XDRAG_KIND_INSTRUMENT : MPTMOD_XDRAG_KIND_NOTES;
	return ModuleHost::DispatchPayloadEvent(MPTMOD_EVENT_XDRAG_QUERY, ev);
}


bool DoDrag(CWnd *sourceWnd, Kind kind, const std::string &data)
{
	if(sourceWnd == nullptr || data.empty() || Format() == 0)
		return false;

	BlobHeader header{};
	std::memcpy(header.magic, Magic, sizeof(Magic));
	header.version = Version;
	header.kind = static_cast<uint32>(kind);
	if(data.size() > std::numeric_limits<uint32>::max() - sizeof(BlobHeader))
		return false;
	header.size = static_cast<uint32>(data.size());

	const size_t total = sizeof(header) + data.size();
	HGLOBAL hMem = ::GlobalAlloc(GMEM_MOVEABLE, total);
	if(hMem == nullptr)
		return false;
	void *mem = ::GlobalLock(hMem);
	if(mem == nullptr)
	{
		::GlobalFree(hMem);
		return false;
	}
	std::memcpy(mem, &header, sizeof(header));
	std::memcpy(static_cast<std::byte *>(mem) + sizeof(header), data.data(), data.size());
	::GlobalUnlock(hMem);

	COleDataSource source;
	source.CacheGlobalData(Format(), hMem);
	return source.DoDragDrop(DROPEFFECT_COPY) != DROPEFFECT_NONE;
}


BOOL DropTarget::Register(CWnd *wnd, Handler handler)
{
	m_handler = std::move(handler);
	return COleDropTarget::Register(wnd);
}


DROPEFFECT DropTarget::CanDrop(CPoint point) const
{
	if(m_handler && m_payload.kind != Kind::None && m_handler(m_payload, point, false))
		return DROPEFFECT_COPY;
	return DROPEFFECT_NONE;
}


DROPEFFECT DropTarget::OnDragEnter(CWnd * /*pWnd*/, COleDataObject *pDataObject, DWORD /*dwKeyState*/, CPoint point)
{
	m_payload = {};
	m_accept = false;
	if(pDataObject == nullptr || Format() == 0 || !pDataObject->IsDataAvailable(Format()))
		return DROPEFFECT_NONE;

	FORMATETC fmt = {static_cast<CLIPFORMAT>(Format()), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
	STGMEDIUM stgm{};
	if(!pDataObject->GetData(Format(), &stgm))
		return DROPEFFECT_NONE;

	bool ok = false;
	if(stgm.tymed == TYMED_HGLOBAL && stgm.hGlobal != nullptr)
	{
		const SIZE_T size = ::GlobalSize(stgm.hGlobal);
		if(const void *mem = ::GlobalLock(stgm.hGlobal))
		{
			Payload payload;
			ok = ParseBlob(mem, size, payload);
			if(ok)
				m_payload = std::move(payload);
			::GlobalUnlock(stgm.hGlobal);
		}
	}
	::ReleaseStgMedium(&stgm);
	if(!ok)
		return DROPEFFECT_NONE;
	if(!PayloadSupported(m_payload.kind))
	{
		m_payload = {};
		return DROPEFFECT_NONE;
	}

	m_accept = true;
	return CanDrop(point);
}


DROPEFFECT DropTarget::OnDragOver(CWnd * /*pWnd*/, COleDataObject * /*pDataObject*/, DWORD /*dwKeyState*/, CPoint point)
{
	if(!m_accept)
		return DROPEFFECT_NONE;
	return CanDrop(point);
}


void DropTarget::OnDragLeave(CWnd * /*pWnd*/)
{
	m_accept = false;
	m_payload = {};
}


BOOL DropTarget::OnDrop(CWnd * /*pWnd*/, COleDataObject * /*pDataObject*/, DROPEFFECT /*dropEffect*/, CPoint point)
{
	const bool accept = m_accept && m_payload.kind != Kind::None;
	const Payload payload = m_payload;
	m_accept = false;
	m_payload = {};
	if(!accept || !m_handler)
		return FALSE;
	return m_handler(payload, point, true) ? TRUE : FALSE;
}

}  // namespace CrossModuleDrag

OPENMPT_NAMESPACE_END
