/*
 * Undo.h
 * ------
 * Purpose: Editor undo buffer functionality.
 * Notes  : (currently none)
 * Authors: Olivier Lapicque
 *          OpenMPT Devs
 * The OpenMPT source code is released under the BSD license. Read LICENSE for more details.
 */


#pragma once

#include "openmpt/all/BuildSettings.hpp"
#include "../soundlib/Snd_defs.h"
#include "../tracklib/Types.h"
#include <cstdint>
#include <string>

OPENMPT_NAMESPACE_BEGIN

class CModDoc;

/////////////////////////////////////////////////////////////////////////////////////////
// Pattern Undo


class CPatternUndo
{
protected:
	static constexpr auto DELETE_PATTERN = PATTERNINDEX_INVALID;

	struct UndoInfo;

	using undobuf_t = std::vector<UndoInfo>;

	undobuf_t UndoBuffer;
	undobuf_t RedoBuffer;
	CModDoc &modDoc;

	// Pattern undo helper functions
	PATTERNINDEX Undo(undobuf_t &fromBuf, undobuf_t &toBuf, bool linkedFromPrevious);

	bool PrepareBuffer(undobuf_t &buffer, PATTERNINDEX pattern, CHANNELINDEX firstChn, ROWINDEX firstRow, CHANNELINDEX numChns, ROWINDEX numRows, const char *description, bool linkToPrevious, bool storeChannelInfo, bool storeSongMessage = false) const;

	static CString GetName(const undobuf_t &buffer);
	static void RearrangePatterns(undobuf_t &buffer, const std::vector<PATTERNINDEX> &newIndex);

public:
	CPatternUndo(CModDoc &parent);
	~CPatternUndo();

	// Removes all undo steps from the buffer.
	void ClearUndo();
	// Adds a new action to the undo buffer.
	bool PrepareUndo(PATTERNINDEX pattern, CHANNELINDEX firstChn, ROWINDEX firstRow, CHANNELINDEX numChns, ROWINDEX numRows, const char *description, bool linkToPrevious = false, bool storeChannelInfo = false);
	// Adds one pattern action whose undo/redo also restores the song message.
	bool PrepareUndoWithMessage(PATTERNINDEX pattern, CHANNELINDEX firstChn, ROWINDEX firstRow, CHANNELINDEX numChns, ROWINDEX numRows, const char *description);
	// Adds a new action only affecting channel data to the undo buffer.
	bool PrepareChannelUndo(CHANNELINDEX firstChn, CHANNELINDEX numChns, const char *description);
	// Undoes the most recent action.
	PATTERNINDEX Undo();
	// Redoes the most recent action.
	PATTERNINDEX Redo();
	// Returns true if any actions can currently be undone.
	bool CanUndo() const { return !UndoBuffer.empty(); }
	// Returns true if any actions can currently be redone.
	bool CanRedo() const { return !RedoBuffer.empty(); }
	// Returns true if a channel-specific action (no pattern data) can currently be undone.
	bool CanUndoChannelSettings() const;
	// Returns true if a channel-specific action (no pattern data) actions can currently be redone.
	bool CanRedoChannelSettings() const;
	// Remove the latest added undo step from the undo buffer
	void RemoveLastUndoStep();
	// Get name of next undo item
	CString GetUndoName() const { return GetName(UndoBuffer); }
	// Get name of next redo item
	CString GetRedoName() const { return GetName(RedoBuffer); }
	// Adjust undo buffers for rearranged patterns
	void RearrangePatterns(const std::vector<PATTERNINDEX> &newIndex);

#if MPT_MAGIC
	// Link tag support: several undo steps (pattern, instrument, structure) that make up
	// one logical action share the same tag, see CModDoc::UndoMagicDropLink().
	void SetLastUndoLink(uint64_t linkId);
	uint64_t GetUndoLink() const;
	uint64_t GetRedoLink() const;

	// Start position of the most recently undone / redone step, so views can move the cursor back there.
	struct UndoPosition
	{
		PATTERNINDEX pattern = PATTERNINDEX_INVALID;
		ROWINDEX row = 0;
		CHANNELINDEX channel = 0;
		bool valid = false;
	};
	UndoPosition GetLastUndoPosition() const { return lastUndoPosition; }

protected:
	UndoPosition lastUndoPosition;
#endif
};


/////////////////////////////////////////////////////////////////////////////////////////
// Sample Undo

// We will differentiate between different types of undo actions so that we don't have to copy the whole sample everytime.
enum sampleUndoTypes
{
	sundo_none,		// no changes to sample itself, e.g. loop point update
	sundo_update,	// silence, amplify, normalize, dc offset - update complete sample section
	sundo_delete,	// delete part of the sample
	sundo_invert,	// invert sample phase, apply again to undo
	sundo_reverse,	// reverse sample, ditto
	sundo_unsign,	// unsign sample, ditto
	sundo_insert,	// insert data, delete inserted data to undo
	sundo_replace,	// replace complete sample (16->8Bit, up/downsample, downmix to mono, pitch shifting / time stretching, trimming, pasting)
};


class CSampleUndo
{
protected:

	struct UndoInfo;

	using undobuf_t = std::vector<std::vector<UndoInfo>>;
	undobuf_t UndoBuffer;
	undobuf_t RedoBuffer;

	CModDoc &modDoc;

	// Sample undo helper functions
	void ClearUndo(undobuf_t &buffer, const SAMPLEINDEX smp);
	void DeleteStep(undobuf_t &buffer, const SAMPLEINDEX smp, const size_t step);
	bool SampleBufferExists(const undobuf_t &buffer, const SAMPLEINDEX smp) const;
	void RestrictBufferSize(undobuf_t &buffer, size_t &capacity);
	size_t GetBufferCapacity(const undobuf_t &buffer) const;
	void RearrangeSamples(undobuf_t &buffer, const std::vector<SAMPLEINDEX> &newIndex);

	bool PrepareBuffer(undobuf_t &buffer, const SAMPLEINDEX smp, sampleUndoTypes changeType, const char *description, SmpLength changeStart, SmpLength changeEnd, SampleChannelSelection channelSelection);
	bool Undo(undobuf_t &fromBuf, undobuf_t &toBuf, const SAMPLEINDEX smp);

public:
	CSampleUndo(CModDoc &parent);
	~CSampleUndo();

	// Sample undo functions
	void ClearUndo();
	void ClearUndo(const SAMPLEINDEX smp) { ClearUndo(UndoBuffer, smp); ClearUndo(RedoBuffer, smp); }
	bool PrepareUndo(const SAMPLEINDEX smp, sampleUndoTypes changeType, const char *description, SmpLength changeStart = 0, SmpLength changeEnd = 0, SampleChannelSelection channelSelection = SampleChannelSelection::Both);
	bool Undo(const SAMPLEINDEX smp);
	bool Redo(const SAMPLEINDEX smp);
	bool CanUndo(const SAMPLEINDEX smp) const { return SampleBufferExists(UndoBuffer, smp) && !UndoBuffer[smp - 1].empty(); }
	bool CanRedo(const SAMPLEINDEX smp) const { return SampleBufferExists(RedoBuffer, smp) && !RedoBuffer[smp - 1].empty(); }
	void RemoveLastUndoStep(const SAMPLEINDEX smp);
	const char *GetUndoName(const SAMPLEINDEX smp) const;
	const char *GetRedoName(const SAMPLEINDEX smp) const;
	void RestrictBufferSize();
	void RearrangeSamples(const std::vector<SAMPLEINDEX> &newIndex) { RearrangeSamples(UndoBuffer, newIndex); RearrangeSamples(RedoBuffer, newIndex); }
};


/////////////////////////////////////////////////////////////////////////////////////////
// Instrument Undo


class CInstrumentUndo
{
protected:

	struct UndoInfo;

	using undobuf_t = std::vector<std::vector<UndoInfo>>;
	undobuf_t UndoBuffer;
	undobuf_t RedoBuffer;

	CModDoc &modDoc;

	// Instrument undo helper functions
	void ClearUndo(undobuf_t &buffer, const INSTRUMENTINDEX ins);
	void DeleteStep(undobuf_t &buffer, const INSTRUMENTINDEX ins, const size_t step);
	bool InstrumentBufferExists(const undobuf_t &buffer, const INSTRUMENTINDEX ins) const;
	void RearrangeInstruments(undobuf_t &buffer, const std::vector<INSTRUMENTINDEX> &newIndex);
	void RearrangeSamples(undobuf_t &buffer, const INSTRUMENTINDEX ins, std::vector<SAMPLEINDEX> &newIndex);

	bool PrepareBuffer(undobuf_t &buffer, const INSTRUMENTINDEX ins, const char *description, EnvelopeType envType);
	bool Undo(undobuf_t &fromBuf, undobuf_t &toBuf, const INSTRUMENTINDEX ins);

public:
	CInstrumentUndo(CModDoc &parent);
	~CInstrumentUndo();

	// Instrument undo functions
	void ClearUndo();
	void ClearUndo(const INSTRUMENTINDEX ins) { ClearUndo(UndoBuffer, ins); ClearUndo(RedoBuffer, ins); }
	bool PrepareUndo(const INSTRUMENTINDEX ins, const char *description, EnvelopeType envType = ENV_MAXTYPES);
	bool Undo(const INSTRUMENTINDEX ins);
	bool Redo(const INSTRUMENTINDEX ins);
	// 回滚本次临时音色编辑，并移除回滚产生的 redo 步骤。
	bool RollbackLastInstrumentEdit(const INSTRUMENTINDEX ins);
	bool CanUndo(const INSTRUMENTINDEX ins) const { return InstrumentBufferExists(UndoBuffer, ins) && !UndoBuffer[ins - 1].empty(); }
	bool CanRedo(const INSTRUMENTINDEX ins) const { return InstrumentBufferExists(RedoBuffer, ins) && !RedoBuffer[ins - 1].empty(); }
	void RemoveLastUndoStep(const INSTRUMENTINDEX ins);
	const char *GetUndoName(const INSTRUMENTINDEX ins) const;
	const char *GetRedoName(const INSTRUMENTINDEX ins) const;
	void RearrangeInstruments(const std::vector<INSTRUMENTINDEX> &newIndex) { RearrangeInstruments(UndoBuffer, newIndex); RearrangeInstruments(RedoBuffer, newIndex); }
	void RearrangeSamples(const INSTRUMENTINDEX ins, std::vector<SAMPLEINDEX> &newIndex) { RearrangeSamples(UndoBuffer, ins, newIndex); RearrangeSamples(RedoBuffer, ins, newIndex); }

#if MPT_MAGIC
	// Undo for structural instrument changes (adding / removing instruments).
	// The snapshot is a self-contained ITI file so that deleted instruments can be restored.
	struct StructureStep
	{
		INSTRUMENTINDEX ins = 0;
		bool wasAdded = false;
		std::string snapshot;
		uint64_t linkId = 0;
	};
	void RecordInstrumentAdded(INSTRUMENTINDEX ins);
	void RecordInstrumentRemoved(INSTRUMENTINDEX ins, std::string snapshot);
	bool CanUndoStructure() const { return !StructureUndo.empty(); }
	bool CanRedoStructure() const { return !StructureRedo.empty(); }
	// Undo / redo the latest structural change. Returns false when nothing was done.
	bool UndoStructure();
	bool RedoStructure();
	// 仅回滚最新且匹配的新增音色，不改动更早的结构历史。
	bool RollbackLastStructureAddition(INSTRUMENTINDEX ins);
	const char *GetStructureUndoName() const;
	const char *GetStructureRedoName() const;
	void ClearStructureUndo() { StructureUndo.clear(); StructureRedo.clear(); }
	// Suspend recording of structural changes (used while undo/redo restores an instrument itself).
	void SuspendStructureRecording(bool suspend) { structureSuspended = suspend; }
	// Link tag support, see CPatternUndo.
	void SetLastUndoLink(INSTRUMENTINDEX ins, uint64_t linkId);
	uint64_t GetUndoLink(INSTRUMENTINDEX ins) const;
	uint64_t GetRedoLink(INSTRUMENTINDEX ins) const;
	void SetLastStructureLink(uint64_t linkId);
	uint64_t GetStructureUndoLink() const;
	uint64_t GetStructureRedoLink() const;

protected:
	std::vector<StructureStep> StructureUndo, StructureRedo;
	bool structureSuspended = false;
#endif
};


OPENMPT_NAMESPACE_END
