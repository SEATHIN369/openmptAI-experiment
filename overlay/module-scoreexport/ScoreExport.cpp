/*
 * ScoreExport.cpp
 * ---------------
 * Purpose: OpenMPT functional module: export the notes of one instrument in
 *          the current order list as a single-track Standard MIDI File, for
 *          engraving in MuseScore and similar tools.
 * Notes  : Row length and tempo are taken from the song (row duration and
 *          current BPM), so a row keeps its real note value; 480 PPQ, 4/4,
 *          velocity 100. Built without MFC; all song data is read through
 *          MptModHostV3 callbacks.
 * Authors: OpenMPT Devs
 * The OpenMPT source code is released under the BSD license. Read LICENSE for more details.
 */

#include "../mptrack/ModuleApi.h"

#include <windows.h>

#include <stdint.h>
#include <algorithm>
#include <limits>
#include <string>
#include <vector>


namespace
{

const uint32_t kPPQ = 480;
const uint32_t kDefaultTicksPerRow = kPPQ / 4;
const uint32_t kMaxMidiDelta = 0x0FFFFFFFu;
const uint8_t kVelocity = 100;
const uint32_t kInvalidOrderEntry = 0xFFFFFFFFu;

const wchar_t *kCaption = L"\u5BFC\u51FA\u4E3A MIDI \u8C31\u9762";

struct MidiEvent
{
	uint64_t tick;
	uint8_t status;
	uint8_t data1;
	uint8_t data2;
	bool off;

	bool operator<(const MidiEvent &other) const
	{
		if(tick != other.tick)
			return tick < other.tick;
		if(off != other.off)
			return off;
		return false;
	}
};

void Report(const MptModHostV3 *host, const wchar_t *text)
{
	if(host->report_error != nullptr)
	{
		host->report_error(host->ctx, kCaption, text);
	}
}

bool HostUsable(const MptModHostV3 *host)
{
	return host != nullptr
		&& host->size >= sizeof(MptModHostV3)
		&& host->version >= 3
		&& host->num_channels != nullptr
		&& host->pattern_rows != nullptr
		&& host->order_count != nullptr
		&& host->order_at != nullptr
		&& host->cell_note != nullptr
		&& host->cell_instrument != nullptr
		&& host->ask_save_path != nullptr;
}

struct Grid
{
	uint32_t ticksPerRow = kDefaultTicksPerRow;
	uint32_t microsecondsPerQuarter = 500000;
};

Grid SongGrid(const MptModHostV3 *host)
{
	Grid grid;
	const double rowMs = host->row_duration_ms != nullptr ? host->row_duration_ms(host->ctx) : 0.0;
	const double bpm = host->current_bpm != nullptr ? host->current_bpm(host->ctx) : 0.0;
	if(rowMs > 0.0 && bpm > 1.0)
	{
		const double ticks = static_cast<double>(kPPQ) * rowMs * bpm / 60000.0;
		if(ticks >= 1.0 && ticks <= static_cast<double>(kPPQ) * 4.0)
		{
			grid.ticksPerRow = static_cast<uint32_t>(ticks + 0.5);
		}
		const double usPerQuarter = 60000000.0 / bpm;
		if(usPerQuarter >= 1.0 && usPerQuarter <= 16777215.0)
		{
			grid.microsecondsPerQuarter = static_cast<uint32_t>(usPerQuarter + 0.5);
		}
	}
	return grid;
}

void PutVarInt(std::string &track, uint32_t value)
{
	std::string tmp;
	do
	{
		tmp.push_back(static_cast<char>(value & 0x7F));
		value >>= 7;
	} while(value != 0);
	for(auto it = tmp.rbegin(); it != tmp.rend(); ++it)
	{
		uint8_t byte = static_cast<uint8_t>(*it);
		if(it + 1 != tmp.rend())
			byte |= 0x80;
		track.push_back(static_cast<char>(byte));
	}
}

bool IsCloseNote(uint32_t note)
{
	return note == MPTMOD_CELL_NOTE_NOTECUT
		|| note == MPTMOD_CELL_NOTE_FADE
		|| note == MPTMOD_CELL_NOTE_PC
		|| note == MPTMOD_CELL_NOTE_PCS
		|| note == MPTMOD_CELL_NOTE_KEYOFF;
}

bool ExportInstrument(const MptModHostV3 *host, uint32_t instrument)
{
	// Unique patterns of the current order list, in play order.
	std::vector<uint32_t> order;
	const uint32_t orderCount = host->order_count(host->ctx);
	for(uint32_t i = 0; i < orderCount; i++)
	{
		const uint32_t pat = host->order_at(host->ctx, i);
		if(pat == kInvalidOrderEntry || host->pattern_rows(host->ctx, pat) == 0)
			continue;
		if(std::find(order.begin(), order.end(), pat) == order.end())
			order.push_back(pat);
	}
	if(order.empty())
	{
		Report(host, L"\u5F53\u524D\u987A\u5E8F\u6CA1\u6709\u53EF\u7528\u4E3B\u9898\u3002");
		return false;
	}

	const Grid grid = SongGrid(host);
	const uint32_t numChannels = host->num_channels(host->ctx);
	std::vector<uint32_t> runningInstrument(numChannels, 0);
	std::vector<bool> noteOpen(numChannels, false);
	std::vector<uint8_t> lastKey(numChannels, 0);
	std::vector<MidiEvent> events;

	uint64_t tick = 0;
	const auto closeNote = [&](uint32_t chn)
	{
		if(noteOpen[chn])
		{
			events.push_back(MidiEvent{tick, 0x80, lastKey[chn], 0, true});
			noteOpen[chn] = false;
		}
	};

	for(size_t o = 0; o < order.size(); o++)
	{
		const uint32_t pat = order[o];
		const uint32_t rows = host->pattern_rows(host->ctx, pat);
		for(uint32_t row = 0; row < rows; row++)
		{
			for(uint32_t chn = 0; chn < numChannels; chn++)
			{
				const uint32_t instr = host->cell_instrument(host->ctx, pat, row, chn);
				if(instr != 0)
					runningInstrument[chn] = instr;

				const uint32_t note = host->cell_note(host->ctx, pat, row, chn);
				if(note == MPTMOD_CELL_NOTE_NONE)
					continue;
				if(IsCloseNote(note))
				{
					closeNote(chn);
					continue;
				}
				if(note < MPTMOD_CELL_NOTE_MIN || note > MPTMOD_CELL_NOTE_MAX)
					continue;
				if(runningInstrument[chn] != instrument)
					continue;

				int keyValue = static_cast<int>(note) - static_cast<int>(MPTMOD_CELL_NOTE_MIN) + 12;
				if(keyValue > 127)
					keyValue = 127;
				const uint8_t key = static_cast<uint8_t>(keyValue);
				closeNote(chn);
				events.push_back(MidiEvent{tick, 0x90, key, kVelocity, false});
				lastKey[chn] = key;
				noteOpen[chn] = true;
			}
			if(tick > (std::numeric_limits<uint64_t>::max)() - grid.ticksPerRow)
			{
				Report(host, L"\u4E3B\u9898\u65F6\u957F\u8D85\u51FA\u53EF\u5BFC\u51FA\u8303\u56F4\u3002");
				return false;
			}
			tick += grid.ticksPerRow;
		}
		for(uint32_t chn = 0; chn < numChannels; chn++)
		{
			closeNote(chn);
		}
	}

	if(events.empty())
	{
		Report(host, L"\u8BE5\u4E50\u5668\u5728\u5F53\u524D\u987A\u5E8F\u91CC\u6CA1\u6709\u97F3\u7B26\u3002");
		return false;
	}
	std::stable_sort(events.begin(), events.end());

	const wchar_t *path = host->ask_save_path(host->ctx, kCaption, L"mid", L"MIDI \u6587\u4EF6 (*.mid)|*.mid||");
	if(path == nullptr || path[0] == L'\0')
	{
		return false;
	}
	const std::wstring pathCopy(path);

	std::string track;
	PutVarInt(track, 0);
	const char name[] = "\xFF\x03\x0BScore Track";
	track.append(name, sizeof(name) - 1);
	PutVarInt(track, 0);
	const uint8_t tempo[] = {
		0xFF, 0x51, 0x03,
		static_cast<uint8_t>((grid.microsecondsPerQuarter >> 16) & 0xFF),
		static_cast<uint8_t>((grid.microsecondsPerQuarter >> 8) & 0xFF),
		static_cast<uint8_t>(grid.microsecondsPerQuarter & 0xFF)};
	track.append(reinterpret_cast<const char *>(tempo), sizeof(tempo));
	PutVarInt(track, 0);
	const uint8_t timesig[] = {0xFF, 0x58, 0x04, 0x04, 0x02, 0x18, 0x08};
	track.append(reinterpret_cast<const char *>(timesig), sizeof(timesig));

	uint64_t lastTick = 0;
	for(const MidiEvent &ev : events)
	{
		const uint64_t delta = ev.tick - lastTick;
		if(delta > kMaxMidiDelta)
		{
			Report(host, L"\u4E3B\u9898\u4E2D\u76F8\u90BB\u97F3\u7B26\u65F6\u95F4\u8DDD\u8D85\u51FA MIDI \u683C\u5F0F\u9650\u5236\u3002");
			return false;
		}
		PutVarInt(track, static_cast<uint32_t>(delta));
		lastTick = ev.tick;
		const uint8_t msg[] = {ev.status, ev.data1, ev.data2};
		track.append(reinterpret_cast<const char *>(msg), sizeof(msg));
	}
	PutVarInt(track, 0);
	const uint8_t endOfTrack[] = {0xFF, 0x2F, 0x00};
	track.append(reinterpret_cast<const char *>(endOfTrack), sizeof(endOfTrack));
	if(track.size() > (std::numeric_limits<uint32_t>::max)())
	{
		Report(host, L"\u5BFC\u51FA\u6570\u636E\u8D85\u51FA MIDI \u6587\u4EF6\u5927\u5C0F\u9650\u5236\u3002");
		return false;
	}

	std::string file;
	file.append("MThd", 4);
	const uint8_t header[] = {0, 0, 0, 6, 0, 0, 0, 1, 0x01, 0xE0};
	file.append(reinterpret_cast<const char *>(header), sizeof(header));
	file.append("MTrk", 4);
	const uint32_t trackSize = static_cast<uint32_t>(track.size());
	const uint8_t sizeBytes[] = {
		static_cast<uint8_t>(trackSize >> 24), static_cast<uint8_t>(trackSize >> 16),
		static_cast<uint8_t>(trackSize >> 8), static_cast<uint8_t>(trackSize)};
	file.append(reinterpret_cast<const char *>(sizeBytes), sizeof(sizeBytes));
	file.append(track);

	HANDLE handle = CreateFileW(pathCopy.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if(handle == INVALID_HANDLE_VALUE)
	{
		Report(host, L"\u65E0\u6CD5\u5199\u5165\u6587\u4EF6\u3002");
		return false;
	}
	bool ok = true;
	size_t written = 0;
	while(written < file.size())
	{
		DWORD chunk = 0;
		const DWORD remaining = static_cast<DWORD>(std::min<size_t>(file.size() - written, 1u << 20));
		if(!WriteFile(handle, file.data() + written, remaining, &chunk, nullptr) || chunk == 0)
		{
			ok = false;
			break;
		}
		written += chunk;
	}
	CloseHandle(handle);
	if(!ok)
	{
		Report(host, L"\u5199\u5165\u6587\u4EF6\u65F6\u51FA\u9519\u3002");
	}
	return ok;
}

int32_t OnMenuQuery(MptModMenuEvent *ev)
{
	if(ev->target != MPTMOD_MENU_TARGET_INSTRUMENT_MAP || ev->instrument == 0)
	{
		return 0;
	}
	if(ev->commands == nullptr || ev->num_commands == 0 || !HostUsable(ev->host))
	{
		return 0;
	}
	ev->commands[0].id = L"export-midi";
	ev->commands[0].label = L"\u5BFC\u51FA\u4E3A MIDI \u8C31\u9762(&M)...";
	return 1;
}

int32_t OnMenuCommand(MptModMenuEvent *ev)
{
	if(ev->target != MPTMOD_MENU_TARGET_INSTRUMENT_MAP || ev->command == nullptr)
	{
		return 0;
	}
	if(wcscmp(ev->command, L"export-midi") != 0 || ev->instrument == 0 || !HostUsable(ev->host))
	{
		return 0;
	}
	ExportInstrument(ev->host, ev->instrument);
	return 1;
}

}	// namespace


extern "C"
{

MPTMOD_EXPORT int32_t __cdecl MptModQueryInfo(MptModInfo *info)
{
	if(info == nullptr || info->size < sizeof(MptModInfo))
	{
		return 0;
	}
	info->abi_version = MPTMOD_ABI_VERSION;
	info->id = L"score-export";
	info->name = L"\u66F2\u8C31\u5BFC\u51FA";
	info->version = L"1.0";
	info->exe_min = L"1.33.00.27";
	info->exe_max = nullptr;
	return 1;
}

MPTMOD_EXPORT int32_t __cdecl MptModInit(const MptModHostV1 *)
{
	return 1;
}

MPTMOD_EXPORT void __cdecl MptModShutdown()
{
}

MPTMOD_EXPORT int32_t __cdecl MptModOnEvent(uint32_t event, const void *payload)
{
	if(payload == nullptr)
	{
		return 0;
	}
	auto *menuEvent = const_cast<MptModMenuEvent *>(static_cast<const MptModMenuEvent *>(payload));
	if(menuEvent->size < sizeof(MptModMenuEvent))
	{
		return 0;
	}
	switch(event)
	{
	case MPTMOD_EVENT_MENU_QUERY:
		return OnMenuQuery(menuEvent);
	case MPTMOD_EVENT_MENU_COMMAND:
		return OnMenuCommand(menuEvent);
	default:
		return 0;
	}
}

}	// extern "C"
