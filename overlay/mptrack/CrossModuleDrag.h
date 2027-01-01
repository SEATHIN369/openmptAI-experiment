/*
 * CrossModuleDrag.h
 * -----------------
 * Purpose: Drag & drop of instruments and pattern data between module windows,
 *          including windows of other OpenMPT processes.
 * Notes  : (currently none)
 * Authors: OpenMPT Devs
 * The OpenMPT source code is released under the BSD license. Read LICENSE for more details.
 */


#pragma once

#include "openmpt/all/BuildSettings.hpp"

#include "../soundlib/Snd_defs.h"

#include <functional>
#include <string>

OPENMPT_NAMESPACE_BEGIN

class CSoundFile;
class CModDoc;
class PatternRect;

namespace CrossModuleDrag
{
enum class Kind : uint32
{
	None = 0,
	Instrument = 1,
	Notes = 2,
};

struct Payload
{
	Kind kind = Kind::None;
	std::string data;
};

// Registered clipboard format used to transfer the payload between windows / processes.
CLIPFORMAT Format();

// Serialize the given instrument into the self-contained ITI representation.
bool SerializeInstrument(const CSoundFile &sndFile, INSTRUMENTINDEX instr, std::string &out);
bool SerializeInstrumentFile(const mpt::PathString &path, std::string &out);
// Add the instrument contained in the payload to the given module. Returns the new instrument index or INSTRUMENTINDEX_INVALID.
INSTRUMENTINDEX ImportInstrument(CModDoc &modDoc, const std::string &data);

// Cross-window drag is provided by a functional module; without one these
// helpers report that the feature is unavailable and no OLE drag is started.
bool PayloadSupported(Kind kind);

// Serialize a pattern selection together with every instrument it references, so that
// dropping it into a module that does not know these instruments still produces sound.
// Returns an empty string when no module provides cross-window drag.
std::string SerializeNotes(const CSoundFile &sndFile, PATTERNINDEX pattern, const PatternRect &selection);
// Unpack a notes payload: add any missing instruments to the module and rewrite the
// instrument numbers in the pattern data to point at them. Returns the clipboard text.
std::string ImportNotes(CModDoc &modDoc, const std::string &payload);

// Start an OLE drag operation carrying the given payload.
bool DoDrag(CWnd *sourceWnd, Kind kind, const std::string &data);


class DropTarget : public COleDropTarget
{
public:
	// Handler is called with the dragged payload, the client coordinates and whether the drop should be performed.
	using Handler = std::function<bool(const Payload &, CPoint clientPoint, bool doDrop)>;

	BOOL Register(CWnd *wnd, Handler handler);

	DROPEFFECT OnDragEnter(CWnd *pWnd, COleDataObject *pDataObject, DWORD dwKeyState, CPoint point) override;
	DROPEFFECT OnDragOver(CWnd *pWnd, COleDataObject *pDataObject, DWORD dwKeyState, CPoint point) override;
	void OnDragLeave(CWnd *pWnd) override;
	BOOL OnDrop(CWnd *pWnd, COleDataObject *pDataObject, DROPEFFECT dropEffect, CPoint point) override;

private:
	DROPEFFECT CanDrop(CPoint point) const;

	Handler m_handler;
	Payload m_payload;
	bool m_accept = false;
};

}  // namespace CrossModuleDrag

OPENMPT_NAMESPACE_END
