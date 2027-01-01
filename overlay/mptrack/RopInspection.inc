// 由 ModuleHost.cpp 在主线程调用。仅在复制播放状态时短暂持有音频锁。
namespace Inspection
{
using Json = nlohmann::json;

std::string Utf8(const mpt::ustring &s)
{
	return mpt::ToCharset(mpt::Charset::UTF8, s);
}

struct Reader
{
	CSoundFile &snd;
	const RopInspection &q;
	Json &out;

	std::string Text(const std::string &s) const
	{
		return Utf8(mpt::ToUnicode(snd.GetCharsetInternal(), s));
	}

	// start 是从零开始的目录偏移，条目里的 index 则沿用宿主对象编号。
	template<typename F>
	bool Page(uint32_t total, F entry) const
	{
		if(q.start > total || (total && q.start == total)) return false;
		const auto end = q.start + std::min(q.count, total - q.start);
		out["total"] = total;
		out["start"] = q.start;
		out["next"] = end < total ? Json(end) : Json(nullptr);
		auto &items = out["items"] = Json::array();
		for(auto i = q.start; i < end; ++i) items.push_back(entry(i));
		return true;
	}

	bool Overview() const
	{
		const auto &seq = snd.Order();
		const auto &spec = snd.GetModSpecifications();
		const auto plugins = std::count_if(snd.m_MixPlugins.begin(), snd.m_MixPlugins.end(), [](const auto &p){ return p.IsValidPlugin(); });
		const auto songFlags = snd.m_SongFlags.GetRaw();
		Json songFlagNames = Json::array();
		const std::pair<uint32, const char *> knownSongFlags[] = {
			{SONG_FASTPORTAS,"SONG_FASTPORTAS"},{SONG_FASTVOLSLIDES,"SONG_FASTVOLSLIDES"},
			{SONG_ITOLDEFFECTS,"SONG_ITOLDEFFECTS"},{SONG_ITCOMPATGXX,"SONG_ITCOMPATGXX"},
			{SONG_LINEARSLIDES,"SONG_LINEARSLIDES"},{SONG_EXFILTERRANGE,"SONG_EXFILTERRANGE"},
			{SONG_AMIGALIMITS,"SONG_AMIGALIMITS"},{SONG_S3MOLDVIBRATO,"SONG_S3MOLDVIBRATO"},
			{SONG_PT_MODE,"SONG_PT_MODE"},{SONG_ISAMIGA,"SONG_ISAMIGA"},
			{SONG_IMPORTED,"SONG_IMPORTED"},{SONG_PLAYALLSONGS,"SONG_PLAYALLSONGS"},
			{SONG_AUTO_TONEPORTA,"SONG_AUTO_TONEPORTA"},{SONG_AUTO_TONEPORTA_CONT,"SONG_AUTO_TONEPORTA_CONT"},
			{SONG_AUTO_GLOBALVOL,"SONG_AUTO_GLOBALVOL"},{SONG_AUTO_VIBRATO,"SONG_AUTO_VIBRATO"},
			{SONG_AUTO_TREMOLO,"SONG_AUTO_TREMOLO"},{SONG_AUTO_VOLSLIDE_STK,"SONG_AUTO_VOLSLIDE_STK"},
			{SONG_FORMAT_NO_VOLCOL,"SONG_FORMAT_NO_VOLCOL"}};
		for(const auto &[mask, name] : knownSongFlags)
			if(songFlags & mask) songFlagNames.push_back(name);
		const auto tempoMode = snd.m_nTempoMode;
		const char *tempoModeName = tempoMode == TempoMode::Classic ? "classic"
			: tempoMode == TempoMode::Alternative ? "alternative"
			: tempoMode == TempoMode::Modern ? "modern" : "unknown";
		out.update(Json{
			{"format",spec.fileExtension},{"title",Text(snd.GetTitle())},{"artist",Utf8(snd.m_songArtist)},
			{"createdWithVersion",snd.m_dwCreatedWithVersion ? Json(Utf8(snd.m_dwCreatedWithVersion.ToUString())) : Json(nullptr)},
			{"createdWithVersionRaw",snd.m_dwCreatedWithVersion.GetRawVersion()},
			{"messageBytes",snd.m_songMessage.size()},{"tempo",seq.GetDefaultTempo().ToDouble()},{"speed",seq.GetDefaultSpeed()},
			{"tempoMode",tempoModeName},{"tempoModeRaw",static_cast<uint8>(tempoMode)},
			{"songFlags",{{"raw",songFlags},{"names",std::move(songFlagNames)}}},
			{"rowsPerBeat",snd.m_nDefaultRowsPerBeat},{"rowsPerMeasure",snd.m_nDefaultRowsPerMeasure},
			{"globalVolume",snd.m_nDefaultGlobalVolume},{"sequence",snd.Order.GetCurrentSequenceIndex()},
			{"sequences",snd.Order.GetNumSequences()},{"orders",seq.GetLengthTailTrimmed()},
			{"channels",snd.GetNumChannels()},{"patternSlots",snd.Patterns.GetNumPatterns()},
			{"instruments",snd.GetNumInstruments()},{"samples",snd.GetNumSamples()},{"plugins",plugins}});
		return true;
	}

	bool Patterns() const
	{
		return Page(snd.Patterns.GetNumPatterns(), [&](uint32_t i) -> Json {
			const auto index = static_cast<PATTERNINDEX>(i);
			if(!snd.Patterns.IsValidPat(index)) return {{"index",i},{"emptySlot",true}};
			const auto &p = snd.Patterns[index];
			return {{"index",i},{"name",Text(p.GetName())},{"rows",p.GetNumRows()},
				{"rowsPerBeat",p.GetRowsPerBeat()},{"rowsPerMeasure",p.GetRowsPerMeasure()},
				{"overrideSignature",p.GetOverrideSignature()}};
		});
	}

	bool Pattern() const
	{
		if(q.index >= snd.Patterns.GetNumPatterns()) return false;
		const auto index = static_cast<PATTERNINDEX>(q.index);
		if(!snd.Patterns.IsValidPat(index)) return false;
		const auto &p = snd.Patterns[index];
		const auto rows = p.GetNumRows();
		if(q.view == ROP_VIEW_STATS)
		{
			// 每次只扫描一段行，避免在界面线程遍历整曲。
			if(q.start >= rows) return false;
			const auto end = q.start + std::min(q.count, static_cast<uint32_t>(rows) - q.start);
			uint32_t notes = 0, filled = 0, effects = 0, firstRow = 0;
			for(auto r = q.start; r < end; ++r)
				for(CHANNELINDEX ch = 0; ch < snd.GetNumChannels(); ++ch)
				{
					const auto &c = *p.GetpModCommand(static_cast<ROWINDEX>(r),ch);
					notes += c.IsNote();
					filled += !c.IsEmpty();
					effects += !c.IsPcNote() && c.command != CMD_NONE;
					firstRow += !r && !c.IsEmpty();
				}
			out.update(Json{{"rows",rows},{"start",q.start},{"next",end < rows ? Json(end) : Json(nullptr)},
				{"cells",(end - q.start) * snd.GetNumChannels()},{"nonEmpty",filled},{"notes",notes},
				{"effects",effects},{"rowZeroNonEmpty",firstRow}});
			return true;
		}
		if(q.channel >= snd.GetNumChannels() || q.row >= rows) return false;
		const auto &c = *p.GetpModCommand(static_cast<ROWINDEX>(q.row),static_cast<CHANNELINDEX>(q.channel));
		const auto &sequence = snd.Order();
		const auto rowSeconds = snd.GetRowDuration(sequence.GetDefaultTempo(), sequence.GetDefaultSpeed()) / 1000.0;
		out.update(Json{{"note",c.note},{"instrument",c.instr},{"volcmd",c.volcmd},{"volume",c.vol},
			{"command",c.command},{"param",c.param},{"empty",c.IsEmpty()},
			{"timing",{{"row",q.row},{"tempo",sequence.GetDefaultTempo().ToDouble()},
				{"speed",sequence.GetDefaultSpeed()},{"rowSeconds",rowSeconds},
				{"nominalSeconds",q.row * rowSeconds}}}});
		if(c.IsPcNote())
		{
			out.update(Json{{"plugin",c.instr},{"parameter",c.GetValueVolCol()},{"value",c.GetValueEffectCol()}});
			return true;
		}
		if(c.IsNote())
		{
			out["pitch"] = Utf8(snd.GetNoteName(c.note));
			if(c.instr && c.instr <= snd.GetNumInstruments() && snd.Instruments[c.instr])
			{
				const auto &inst = *snd.Instruments[c.instr];
				out["mappedNote"] = inst.NoteMap[c.note - NOTE_MIN];
				out["sample"] = inst.Keyboard[c.note - NOTE_MIN];
				out["plugin"] = inst.nMixPlug;
			} else if(!snd.GetNumInstruments() && c.instr && c.instr <= snd.GetNumSamples())
				out["sample"] = c.instr;
		} else if(c.note)
			out["special"] = c.note == NOTE_KEYOFF ? "off" : c.note == NOTE_NOTECUT ? "cut" : "fade";
		if(c.volcmd != VOLCMD_NONE)
			out["volumeLetter"] = std::string(1,snd.GetModSpecifications().GetVolEffectLetter(c.volcmd));
		if(c.command != CMD_NONE)
		{
			CString name;
			if(EffectInfo(snd).GetEffectName(name,c.command,c.param,true))
				out["effect"] = Utf8(mpt::ToUnicode(name));
			const char letter = snd.GetModSpecifications().GetEffectLetter(c.command);
			out["effectLetter"] = std::string(1,letter);
			if((c.command == CMD_S3MCMDEX || c.command == CMD_MODCMDEX) && (c.param >> 4) == 13)
			{
				out["delayTicks"] = c.param & 15;
				out["delaySeconds"] = (c.param & 15) * rowSeconds / sequence.GetDefaultSpeed();
			}
		}
		return true;
	}

	bool Instrument() const
	{
		if(!q.index || q.index > snd.GetNumInstruments() || !snd.Instruments[q.index]) return false;
		const auto &v = *snd.Instruments[q.index];
		if(q.view == ROP_VIEW_INSTRUMENT)
		{
			const auto resamplingName = [&]() -> const char * {
				switch(v.resampling)
				{
				case SRCMODE_NEAREST: return "nearest";
				case SRCMODE_LINEAR: return "linear";
				case SRCMODE_CUBIC: return "cubic";
				case SRCMODE_SINC8: return "sinc8";
				case SRCMODE_SINC8LP: return "sinc8lp";
				case SRCMODE_DEFAULT: return "default";
				case SRCMODE_AMIGA: return "amiga";
				default: return "unknown";
				}
			}();
			const auto filterName = [&]() -> const char * {
				switch(v.filterMode)
				{
				case FilterMode::Unchanged: return "unchanged";
				case FilterMode::LowPass: return "lowpass";
				case FilterMode::HighPass: return "highpass";
				default: return "unknown";
				}
			}();
			Json synth = {{"scripts",v.synth.m_scripts.size()}};
			Json eventCounts = Json::array();
			for(const auto &script : v.synth.m_scripts) eventCounts.push_back(script.size());
			synth["eventCounts"] = std::move(eventCounts);
			out.update(Json{{"name",Text(v.GetName())},{"filename",Text(v.GetFilename())},{"plugin",v.nMixPlug},
				{"volume",v.nGlobalVol},{"pan",v.nPan},{"fade",v.nFadeOut},{"ramp",v.nVolRampUp},{"flags",v.dwFlags.GetRaw()},
				{"nna",v.nNNA},{"dct",v.nDCT},{"dna",v.nDNA},{"volumeSwing",v.nVolSwing},{"panSwing",v.nPanSwing},
				{"cutoff",v.nIFC},{"resonance",v.nIFR},{"cutSwing",v.nCutSwing},{"resSwing",v.nResSwing},
				{"resampling",{{"raw",static_cast<uint8>(v.resampling)},{"name",resamplingName}}},
				{"filterMode",{{"raw",static_cast<uint8>(v.filterMode)},{"name",filterName}}},
				{"pitchToTempoLock",{{"raw",v.pitchToTempoLock.GetRaw()},{"bpm",v.pitchToTempoLock.ToDouble()},
					{"integer",v.pitchToTempoLock.GetInt()},{"fraction",v.pitchToTempoLock.GetFract()}}},
				{"tuning",v.pTuning ? Json{{"name",Utf8(v.pTuning->GetName())}} : Json(nullptr)},
				{"synth",std::move(synth)},
				{"pitchPanCenter",v.nPPC},{"pitchPanSeparation",v.nPPS},{"midiChannel",v.nMidiChannel},
				{"midiBank",v.wMidiBank},{"midiProgram",v.nMidiProgram},{"drumKey",v.nMidiDrumKey},
				{"pitchWheelDepth",v.midiPWD},{"velocityHandling",v.pluginVelocityHandling},{"volumeHandling",v.pluginVolumeHandling},
				{"volumeNodes",v.VolEnv.size()},{"panNodes",v.PanEnv.size()},{"pitchNodes",v.PitchEnv.size()}});
			return true;
		}
		if(q.view == ROP_VIEW_MAP)
		{
			out["columns"] = {"note","mappedNote","sample"};
			return Page(static_cast<uint32_t>(v.Keyboard.size()), [&](uint32_t i) {
				return Json::array({i + NOTE_MIN,v.NoteMap[i],v.Keyboard[i]});
			});
		}
		const auto &env = q.view == ROP_VIEW_VOLUMEENV ? v.VolEnv : q.view == ROP_VIEW_PANENV ? v.PanEnv : v.PitchEnv;
		out.update(Json{{"flags",env.dwFlags.GetRaw()},{"enabled",env.dwFlags[ENV_ENABLED]},
			{"carry",env.dwFlags[ENV_CARRY]},{"filter",env.dwFlags[ENV_FILTER]},
			{"loop",{env.nLoopStart,env.nLoopEnd}},{"sustain",{env.nSustainStart,env.nSustainEnd}},{"release",env.nReleaseNode},
			{"columns",{"tick","value"}}});
		return Page(env.size(), [&](uint32_t i){ return Json::array({env[i].tick,env[i].value}); });
	}

	bool Sample() const
	{
		if(!q.index || q.index > snd.GetNumSamples()) return false;
		const auto i = static_cast<SAMPLEINDEX>(q.index);
		const auto &s = snd.GetSample(i);
		const auto rate = s.GetSampleRate(snd.GetType());
		const auto channels = s.GetNumChannels();
		const auto read = [&](size_t offset) -> int {
			return s.GetElementarySampleSize() == 2 ? s.sample16()[offset] : s.sample8()[offset];
		};
		if(q.view == ROP_VIEW_SAMPLE)
		{
			Json cues = Json::array();
			for(const auto cue : s.cues) cues.push_back(cue);
			out.update(Json{{"name",Text(snd.GetSampleName(i))},{"filename",Text(s.GetFilename())},{"frames",s.nLength},
				{"loaded",s.HasSampleData()},{"bits",8 * s.GetElementarySampleSize()},{"channels",channels},{"rate",rate},
				{"secondsAtC5",rate ? Json(double(s.nLength) / rate) : Json(nullptr)},{"c5Speed",s.nC5Speed},
				{"rootNote",s.rootNote},{"cues",std::move(cues)},
				{"volume",s.nVolume},{"globalVolume",s.nGlobalVol},{"pan",s.nPan},{"fineTune",s.nFineTune},
				{"relativeTone",s.RelativeTone},{"flags",s.uFlags.GetRaw()},{"loop",{s.HasLoop(),s.nLoopStart,s.nLoopEnd,s.HasPingPongLoop()}},
				{"sustain",{s.HasSustainLoop(),s.nSustainStart,s.nSustainEnd,s.HasPingPongSustainLoop()}},
				{"vibrato",{s.nVibType,s.nVibSweep,s.nVibDepth,s.nVibRate}},{"external",s.uFlags[SMP_KEEPONDISK]}});
			if(s.uFlags[SMP_KEEPONDISK]) out["source"] = Utf8(snd.GetSamplePath(i).ToUnicode());
			if(s.HasSampleData() && s.nLength)
			{
				const auto scale = double(1u << (8 * s.GetElementarySampleSize() - 1));
				double sum = 0, peak = 0;
				uint64_t silent = 0, total = static_cast<uint64_t>(s.nLength) * channels;
				for(uint64_t n = 0; n < total; ++n)
				{
					const double value = read(static_cast<size_t>(n)) / scale;
					const double magnitude = std::abs(value);
					sum += value * value;
					peak = std::max(peak, magnitude);
					silent += magnitude <= (1.0 / scale);
				}
				out["peak"] = peak;
				out["rms"] = std::sqrt(sum / total);
				out["silentRatio"] = double(silent) / total;
			}
			return true;
		}
		if(!s.HasSampleData()) return false;
		if(q.view == ROP_VIEW_PCM_BLOCK)
		{
			constexpr uint32_t blockFrames = 512;
			out["framesPerItem"] = blockFrames;
			out["channels"] = channels;
			out["bits"] = 8 * s.GetElementarySampleSize();
			return Page(1u + (s.nLength - 1) / blockFrames, [&](uint32_t block) {
				const size_t first = size_t(block) * blockFrames;
				const size_t end = std::min<size_t>(s.nLength, first + blockFrames);
				Json values = Json::array();
				for(size_t frame = first; frame < end; ++frame)
					for(unsigned ch = 0; ch < channels; ++ch)
						values.push_back(read(frame * channels + ch));
				return Json{{"start",first},{"frames",end - first},{"values",std::move(values)}};
			});
		}
		const uint32_t stride = q.view == ROP_VIEW_PCM ? 1u : 256u;
		out["framesPerItem"] = stride;
		out["channels"] = channels;
		out["bits"] = 8 * s.GetElementarySampleSize();
		return Page(1u + (s.nLength - 1) / stride, [&](uint32_t block) {
			const size_t first = size_t(block) * stride;
			const size_t end = std::min<size_t>(s.nLength,first + stride);
			auto values = Json::array();
			for(unsigned ch = 0; ch < channels; ++ch)
			{
				int lo = read(first * channels + ch), hi = lo;
				for(size_t f = first + 1; f < end; ++f)
				{
					const int sample = read(f * channels + ch);
					lo = std::min(lo,sample);
					hi = std::max(hi,sample);
				}
				values.push_back(lo);
				if(stride > 1) values.push_back(hi);
			}
			return values;
		});
	}

	bool Plugins() const
	{
		std::vector<PLUGINDEX> slots;
		for(PLUGINDEX i = 0; i < MAX_MIXPLUGINS; ++i)
			if(snd.m_MixPlugins[i].IsValidPlugin()) slots.push_back(i);
		return Page(static_cast<uint32_t>(slots.size()), [&](uint32_t i) -> Json {
			const auto &p = snd.m_MixPlugins[slots[i]];
			return {{"index",slots[i] + 1},{"name",Utf8(p.GetName())},{"library",Utf8(p.GetLibraryName())},
				{"loaded",p.pMixPlugin != nullptr},{"bypass",p.IsBypassed()},{"masterEffect",p.IsMasterEffect()},
				{"dry",p.fDryRatio},{"gain",p.GetGain()},{"mixMode",p.GetMixMode()},{"stateBytes",p.pluginData.size()},
				{"output",p.IsOutputToMaster() ? 0 : p.GetOutputPlugin() + 1},{"missing",p.pMixPlugin == nullptr}};
		});
	}

	bool PluginParameters() const
	{
		if(!q.index || q.index > MAX_MIXPLUGINS) return false;
		const auto &mix = snd.m_MixPlugins[q.index - 1];
		if(!mix.IsValidPlugin()) return false;
		out["plugin"] = q.index;
		out["missing"] = mix.pMixPlugin == nullptr;
		if(!mix.pMixPlugin) return Page(0, [](uint32_t) -> Json { return Json::object(); });
		auto *plugin = mix.pMixPlugin;
		return Page(plugin->GetNumVisibleParameters(), [&](uint32_t i) -> Json {
			const auto index = static_cast<PlugParamIndex>(i);
			return {{"index",i},{"name",Utf8(mpt::ToUnicode(plugin->GetParamName(index)))},
				{"value",plugin->GetParameter(index)},{"label",Utf8(mpt::ToUnicode(plugin->GetParamLabel(index)))},
				{"display",Utf8(mpt::ToUnicode(plugin->GetParamDisplay(index)))}};
		});
	}

	bool MidiMacros() const
	{
		const auto &config = snd.m_MidiCfg;
		constexpr uint32_t globalCount = kGlobalMacros;
		constexpr uint32_t parameteredCount = kSFxMacros;
		constexpr uint32_t fixedCount = kZxxMacros;
		return Page(globalCount + parameteredCount + fixedCount, [&](uint32_t i) -> Json {
			if(i < globalCount)
				return {{"index",i},{"group","global"},{"macro",std::string(config.Global[i])}};
			if(i < globalCount + parameteredCount)
				return {{"index",i - globalCount},{"group","SFx"},{"macro",std::string(config.SFx[i - globalCount])}};
			return {{"index",i - globalCount - parameteredCount},{"group","Zxx"},
				{"macro",std::string(config.Zxx[i - globalCount - parameteredCount])}};
		});
	}

	bool Tunings() const
	{
		const auto &tunings = snd.GetTuneSpecificTunings();
		return Page(static_cast<uint32_t>(tunings.GetNumTunings()), [&](uint32_t i) -> Json {
			const auto *tuning = tunings.GetTuning(i);
			if(!tuning) return {{"index",i},{"missing",true}};
			return {{"index",i},{"name",Utf8(tuning->GetName())},
				{"groupSize",tuning->GetGroupSize()},{"groupRatio",tuning->GetGroupRatio()},
				{"fineStepCount",tuning->GetFineStepCount()}};
		});
	}

	bool Dependencies() const
	{
		Json plugins = Json::array(), samples = Json::array();
		for(PLUGINDEX i = 0; i < MAX_MIXPLUGINS; ++i)
		{
			const auto &p = snd.m_MixPlugins[i];
			if(!p.IsValidPlugin()) continue;
			Json item = {{"index",i + 1},{"name",Utf8(p.GetName())},{"library",Utf8(p.GetLibraryName())},
				{"loaded",p.pMixPlugin != nullptr},{"missing",p.pMixPlugin == nullptr}};
			if(p.pMixPlugin)
			{
				auto *plugin = p.pMixPlugin;
				item.update({{"inputs",plugin->GetNumInputChannels()},{"outputs",plugin->GetNumOutputChannels()},
					{"latency",plugin->GetLatency()},{"parameters",plugin->GetNumParameters()},
					{"program",Utf8(mpt::ToUnicode(plugin->GetCurrentProgramName()))}});
				auto &parameters = item["parameterNames"] = Json::array();
				const auto count = std::min<PlugParamIndex>(plugin->GetNumVisibleParameters(), 32);
				for(PlugParamIndex n = 0; n < count; ++n)
					parameters.push_back(Utf8(mpt::ToUnicode(plugin->GetParamName(n))));
			}
			plugins.push_back(std::move(item));
		}
		for(SAMPLEINDEX i = 1; i <= snd.GetNumSamples(); ++i)
		{
			const auto &sample = snd.GetSample(i);
			if(!sample.uFlags[SMP_KEEPONDISK]) continue;
			samples.push_back({{"index",i},{"path",Utf8(snd.GetSamplePath(i).ToUnicode())},
				{"loaded",sample.HasSampleData()}});
		}
		out["plugins"] = std::move(plugins);
		out["externalSamples"] = std::move(samples);
		out["pluginCount"] = out["plugins"].size();
		out["externalSampleCount"] = out["externalSamples"].size();
		return true;
	}

	bool Playback() const
	{
		const auto total = static_cast<uint32_t>(snd.m_PlayState.Chn.size());
		struct Voice { int note, volume, pan, realVolume, realPan, parent, frequency; uint32_t sample, instrument, length, position; bool active; };
		std::array<Voice,16> voices{};
		if(q.view == ROP_VIEW_VOICES && (q.start >= total || q.count > voices.size())) return false;
		uint32_t pat, order, row, tick, speed;
		double tempo;
		bool paused;
		{
			CriticalSection lock;
			pat = snd.GetCurrentPattern();
			order = snd.GetCurrentOrder();
			row = snd.m_PlayState.m_nRow;
			tick = snd.m_PlayState.m_nTickCount;
			tempo = snd.GetMusicTempo().ToDouble();
			speed = snd.GetMusicSpeed();
			paused = snd.IsPaused();
			if(q.view == ROP_VIEW_VOICES)
				for(uint32_t i = 0; i < std::min(q.count,total - q.start); ++i)
				{
					const auto &v = snd.m_PlayState.Chn[q.start + i];
					uint32_t sample = 0, instrument = 0;
					if(v.pModSample)
						for(SAMPLEINDEX si = 1; si <= snd.GetNumSamples(); ++si)
							if(&snd.GetSample(si) == v.pModSample) { sample = si; break; }
					if(v.pModInstrument)
						for(INSTRUMENTINDEX ii = 1; ii <= snd.GetNumInstruments(); ++ii)
							if(snd.Instruments[ii] == v.pModInstrument) { instrument = ii; break; }
					voices[i] = {v.nNote,v.nVolume,v.nPan,v.nRealVolume,v.nRealPan,v.nMasterChn,
						v.nPeriod,sample,instrument,v.nLength,static_cast<uint32_t>(std::max<int32>(0,v.position.GetInt())),
						v.pCurrentSample != nullptr};
				}
		}
		const bool active = CMainFrame::GetMainFrame()->GetModPlaying() == ActiveDocument();
		out.update(Json{{"active",active},
			{"paused",paused},{"sequence",snd.Order.GetCurrentSequenceIndex()},{"pattern",pat},{"order",order},{"row",row},
			{"tick",active ? Json(tick) : Json(nullptr)},{"tempo",tempo},{"speed",speed}});
		if(q.view == ROP_VIEW_PLAYBACK) return true;
		return Page(total, [&](uint32_t i) -> Json {
			const auto &v = voices[i - q.start];
			return {{"index",i},{"active",v.active},{"note",v.note},{"volume",v.volume},{"pan",v.pan},
				{"realVolume",v.realVolume},{"realPan",v.realPan},{"parent",v.parent},{"sample",v.sample},
				{"instrument",v.instrument},{"frequency",v.frequency},{"position",v.position},{"length",v.length}};
		});
	}

	bool ChannelStats() const
	{
		return Page(snd.GetNumChannels(), [&](uint32_t channel) -> Json {
			uint32_t notes = 0, nonEmpty = 0, effects = 0, patterns = 0;
			uint32_t first = UINT32_MAX, last = 0, minimum = 0, maximum = 0;
			std::set<uint32_t> instruments;
			for(PATTERNINDEX i = 0; i < snd.Patterns.GetNumPatterns(); ++i)
			{
				if(!snd.Patterns.IsValidPat(i)) continue;
				++patterns;
				const auto &pattern = snd.Patterns[i];
				for(ROWINDEX row = 0; row < pattern.GetNumRows(); ++row)
				{
					const auto &cell = *pattern.GetpModCommand(row, static_cast<CHANNELINDEX>(channel));
					if(cell.IsEmpty()) continue;
					++nonEmpty;
					first = std::min(first, static_cast<uint32_t>(row));
					last = std::max(last, static_cast<uint32_t>(row));
					if(cell.IsNote()) ++notes;
					if(cell.instr) instruments.insert(cell.instr);
					if(!cell.IsPcNote() && cell.command != CMD_NONE) ++effects;
					if(cell.volcmd != VOLCMD_NONE)
					{
						if(!minimum || cell.vol < minimum) minimum = cell.vol;
						maximum = std::max(maximum, static_cast<uint32_t>(cell.vol));
					}
				}
			}
			Json item = {{"index",channel},{"name",Text(snd.ChnSettings[channel].szName)},
				{"plugin",snd.ChnSettings[channel].nMixPlugin},{"patterns",patterns},
				{"notes",notes},{"nonEmpty",nonEmpty},{"effects",effects},
				{"firstRow",first == UINT32_MAX ? Json(nullptr) : Json(first)},
				{"lastRow",nonEmpty ? Json(last) : Json(nullptr)},
				{"volumeMin",minimum},{"volumeMax",maximum}};
			item["instruments"] = instruments;
			return item;
		});
	}

	bool SequenceTimeline() const
	{
		if(q.index >= snd.Order.GetNumSequences()) return false;
		const auto &sequence = snd.Order(static_cast<SEQUENCEINDEX>(q.index));
		const auto rowSeconds = snd.GetRowDuration(sequence.GetDefaultTempo(), sequence.GetDefaultSpeed()) / 1000.0;
		out["restartPos"] = sequence.GetRestartPos();
		return Page(sequence.GetLengthTailTrimmed(), [&](uint32_t order) -> Json {
			const auto pat = sequence[order];
			Json item = {{"order",order},{"pattern",pat},{"startSeconds",0.0},{"durationSeconds",0.0}};
			double start = 0.0;
			for(ORDERINDEX i = 0; i < order; ++i)
			{
				const auto previous = sequence[i];
				if(previous == PATTERNINDEX_INVALID || previous == PATTERNINDEX_SKIP || !snd.Patterns.IsValidPat(previous)) continue;
				start += snd.Patterns[previous].GetNumRows() * rowSeconds;
			}
			item["startSeconds"] = start;
			if(pat == PATTERNINDEX_INVALID) item["kind"] = "stop";
			else if(pat == PATTERNINDEX_SKIP) item["kind"] = "skip";
			else if(!snd.Patterns.IsValidPat(pat)) item["kind"] = "missing";
			else
			{
				item["kind"] = "pattern";
				item["rows"] = snd.Patterns[pat].GetNumRows();
				const auto &pattern = snd.Patterns[pat];
				item["rowsPerBeat"] = pattern.GetRowsPerBeat();
				item["rowsPerMeasure"] = pattern.GetRowsPerMeasure();
				item["overrideSignature"] = pattern.GetOverrideSignature();
				item["durationSeconds"] = snd.Patterns[pat].GetNumRows() * rowSeconds;
			}
			return item;
		});
	}

	bool AudioAnalysis() const
	{
		const auto sequenceCount = snd.Order.GetNumSequences();
		const auto currentSequence = snd.Order.GetCurrentSequenceIndex();
		Json sequenceDurations = Json::array();
		double totalDuration = 0.0;
		for(SEQUENCEINDEX i = 0; i < sequenceCount; ++i)
		{
			const auto lengths = snd.GetLength(eNoAdjust, GetLengthTarget(true).StartPos(i, 0, 0));
			Json item = {{"index",i},{"orders",snd.Order(i).GetLengthTailTrimmed()},{"durationSeconds",nullptr}};
			if(!lengths.empty())
			{
				const double duration = lengths.back().duration;
				if(std::isfinite(duration) && duration >= 0.0)
				{
					item["durationSeconds"] = duration;
					totalDuration += duration;
				}
				item["segments"] = lengths.size();
			}
			sequenceDurations.push_back(std::move(item));
		}

		Json missing = Json::array();
		uint32_t pluginCount = 0, loadedPlugins = 0;
		for(PLUGINDEX i = 0; i < MAX_MIXPLUGINS; ++i)
		{
			const auto &plugin = snd.m_MixPlugins[i];
			if(!plugin.IsValidPlugin()) continue;
			++pluginCount;
			if(plugin.pMixPlugin != nullptr)
				++loadedPlugins;
			else
				missing.push_back({{"kind","plugin"},{"index",i + 1},{"name",Utf8(plugin.GetName())},
					{"library",Utf8(plugin.GetLibraryName())}});
		}
		for(SAMPLEINDEX i = 1; i <= snd.GetNumSamples(); ++i)
		{
			const auto &sample = snd.GetSample(i);
			if(sample.uFlags[SMP_KEEPONDISK] && !sample.HasSampleData())
				missing.push_back({{"kind","externalSample"},{"index",i},{"path",Utf8(snd.GetSamplePath(i).ToUnicode())}});
		}

		const auto &current = snd.Order(currentSequence);
		const auto currentLengths = snd.GetLength(eNoAdjust, GetLengthTarget(true).StartPos(currentSequence, 0, 0));
		Json currentDuration = nullptr;
		if(!currentLengths.empty() && std::isfinite(currentLengths.back().duration) && currentLengths.back().duration >= 0.0)
			currentDuration = currentLengths.back().duration;
		out.update({{"sampleRate",snd.GetSampleRate()},{"channels",2},{"trackerChannels",snd.GetNumChannels()},
			{"durationSeconds",currentDuration},{"totalDurationSeconds",totalDuration},
			{"sequence",currentSequence},{"sequenceCount",sequenceCount},{"orders",current.GetLengthTailTrimmed()},
			{"sequenceDurations",std::move(sequenceDurations)},
			{"renderMode","metadata"},{"renderAvailable",false},
			{"pluginRendering",{{"available",false},{"plugins",pluginCount},{"loaded",loadedPlugins},
				{"missing",pluginCount - loadedPlugins}}},
			{"missingDependencies",std::move(missing)},
			{"sourceRevision",out["revision"]},{"analysisVersion",1}});
		return true;
	}

	bool Run() const
	{
		const auto &spec = snd.GetModSpecifications();
		switch(q.view)
		{
		case ROP_VIEW_OVERVIEW: return Overview();
		case ROP_VIEW_LIMITS:
			out.update(Json{{"format",spec.fileExtension},{"channels",spec.channelsMax},{"patterns",spec.patternsMax},
				{"rows",spec.patternRowsMax},{"orders",spec.ordersMax},{"sequences",spec.sequencesMax},
				{"instruments",spec.instrumentsMax},{"samples",spec.samplesMax},{"envelopePoints",spec.envelopePointsMax},
				{"speed",spec.speedMax},{"tempo",spec.tempoMaxInt},{"noteMin",spec.noteMin},{"noteMax",spec.noteMax}});
			return true;
		case ROP_VIEW_MESSAGE:
		{
			const auto &message = snd.m_songMessage;
			if(q.start > message.size() || (q.start && q.start == message.size())) return false;
			auto end = std::min<size_t>(message.size(),size_t(q.start) + q.count);
			if(snd.GetCharsetInternal() == mpt::Charset::UTF8)
			{
				const auto continuation = [&](size_t i){ return i < message.size() && (message[i] & 0xc0) == 0x80; };
				if(continuation(q.start)) return false;
				while(end > q.start && continuation(end)) --end;
				if(end == q.start && !message.empty()) return false;
			}
			out["text"] = Text(message.substr(q.start,end - q.start));
			out["next"] = end < message.size() ? Json(end) : Json(nullptr);
			return true;
		}
		case ROP_VIEW_SEQUENCES:
			return Page(snd.Order.GetNumSequences(), [&](uint32_t i) -> Json {
				const auto &seq = snd.Order(static_cast<SEQUENCEINDEX>(i));
				return {{"index",i},{"name",Utf8(seq.GetName())},{"orders",seq.GetLengthTailTrimmed()},
					{"restartPos",seq.GetRestartPos()},{"tempo",seq.GetDefaultTempo().ToDouble()},
					{"speed",seq.GetDefaultSpeed()}};
			});
		case ROP_VIEW_CHANNELS:
			return Page(snd.GetNumChannels(), [&](uint32_t i) -> Json {
				const auto &ch = snd.ChnSettings[i];
				return {{"index",i},{"name",Text(ch.szName)},{"pan",ch.nPan},{"volume",ch.nVolume},{"plugin",ch.nMixPlugin},
					{"color",ch.color == ModChannelSettings::INVALID_COLOR ? Json(nullptr) : Json(ch.color)},
					{"mute",ch.dwFlags[CHN_MUTE]},{"surround",ch.dwFlags[CHN_SURROUND]},{"flags",ch.dwFlags.GetRaw()}};
			});
		case ROP_VIEW_PATTERNS: return Patterns();
		case ROP_VIEW_STATS: case ROP_VIEW_CELL: return Pattern();
		case ROP_VIEW_INSTRUMENTS:
			return Page(snd.GetNumInstruments(), [&](uint32_t i) -> Json {
				const auto *v = snd.Instruments[i + 1];
				if(!v) return {{"index",i + 1},{"emptySlot",true}};
				return {{"index",i + 1},{"name",Text(v->GetName())},{"plugin",v->nMixPlug}};
			});
		case ROP_VIEW_INSTRUMENT: case ROP_VIEW_MAP: case ROP_VIEW_VOLUMEENV:
		case ROP_VIEW_PANENV: case ROP_VIEW_PITCHENV: return Instrument();
		case ROP_VIEW_SAMPLES:
			return Page(snd.GetNumSamples(), [&](uint32_t i) -> Json {
				const auto index = static_cast<SAMPLEINDEX>(i + 1);
				const auto &s = snd.GetSample(index);
				return {{"index",index},{"name",Text(snd.GetSampleName(index))},{"frames",s.nLength},
					{"rate",s.GetSampleRate(snd.GetType())},{"loaded",s.HasSampleData()},{"external",s.uFlags[SMP_KEEPONDISK]}};
			});
		case ROP_VIEW_SAMPLE: case ROP_VIEW_WAVE: case ROP_VIEW_PCM: return Sample();
		case ROP_VIEW_PCM_BLOCK: return Sample();
		case ROP_VIEW_PLUGINS: return Plugins();
		case ROP_VIEW_PLUGIN_PARAMETERS: return PluginParameters();
		case ROP_VIEW_MIDI_MACROS: return MidiMacros();
		case ROP_VIEW_TUNINGS: return Tunings();
		case ROP_VIEW_DEPENDENCIES: return Dependencies();
		case ROP_VIEW_FILE: return true;
		case ROP_VIEW_CHANNEL_STATS: return ChannelStats();
		case ROP_VIEW_SEQUENCE_TIMELINE: return SequenceTimeline();
		case ROP_VIEW_AUDIO_ANALYSIS: return AudioAnalysis();
		case ROP_VIEW_PLAYBACK: case ROP_VIEW_VOICES: return Playback();
		default: return false;
		}
	}
};
}

int32_t InspectProject(RopInspection *q) noexcept
{
	if(!q || q->size != sizeof(*q) || !q->count || q->count > 1024) return ROP_INVALID_RANGE;
	try
	{
		const auto *doc = ActiveDocument();
		if(!doc) return ROP_NO_DOCUMENT;
		if(q->pid && (q->pid != GetCurrentProcessId() || q->document != doc->RopId() || q->revision != doc->RopRevision()))
			return ROP_STALE;
		Inspection::Json result = {{"pid",GetCurrentProcessId()},{"documentId",doc->RopId()},{"revision",doc->RopRevision()}};
		const auto path = doc->GetPathNameMpt();
		Inspection::Json file = {{"path",Inspection::Utf8(path.ToUnicode())},
			{"name",Inspection::Utf8(path.GetFilename().ToUnicode())},
			{"extension",doc->GetSoundFile().GetModSpecifications().fileExtension}};
		std::ifstream input(path.AsNative().c_str(), std::ios::binary | std::ios::ate);
		if(input)
			file["bytes"] = static_cast<uint64_t>(input.tellg());
		result["file"] = std::move(file);
		// GetLength 的现有实现不是 const 成员，但 eNoAdjust 不修改工程内容。
		auto &soundFile = const_cast<CSoundFile &>(doc->GetSoundFile());
		if(!Inspection::Reader{soundFile,*q,result}.Run()) return ROP_INVALID_RANGE;
		const auto data = result.dump(-1,' ',false,Inspection::Json::error_handler_t::replace);
		if(data.size() >= sizeof(q->json)) return ROP_INSPECT_FAILED;
		std::memcpy(q->json,data.c_str(),data.size() + 1);
		return ROP_OK;
	} catch(...)
	{
		return ROP_INSPECT_FAILED;
	}
}


