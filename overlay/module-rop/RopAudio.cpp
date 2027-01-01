#include "RopAudio.h"

#include <windows.h>
#include <lame.h>
#include <opusenc.h>
#include <vorbis/vorbisenc.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace rop
{
namespace
{
constexpr int blockFrames = 4096;

template<typename Process>
void Feed(const FloatAudio &audio, const CheckRender &check, Process process)
{
	std::vector<float> buffer(blockFrames * audio.channels);
	for(size_t offset = 0; offset < audio.frames; offset += blockFrames)
	{
		check();
		const int count = static_cast<int>(std::min<size_t>(blockFrames, audio.frames - offset));
		std::memcpy(buffer.data(), audio.data + offset * audio.channels * sizeof(float), count * audio.channels * sizeof(float));
		if(!std::all_of(buffer.begin(), buffer.begin() + count * audio.channels, [](float s) { return std::isfinite(s); }))
			throw std::runtime_error("non-finite float sample");
		process(buffer.data(), count);
	}
}

std::string SyncSafe(size_t size)
{
	std::string bytes(4, '\0');
	for(int i = 3; i >= 0; --i, size >>= 7) bytes[i] = static_cast<char>(size & 0x7f);
	return bytes;
}

// ID3v2.4 使用 UTF-8。COMM 依次写入语言、空描述和正文。
void WriteId3(std::ofstream &out, const Tags &tags)
{
	if(tags.empty()) return;
	static const Tags ids{{"title","TIT2"},{"artist","TPE1"},{"album","TALB"},{"comment","COMM"}};
	std::string frames;
	for(const auto &[key, value] : tags)
	{
		std::string body(1, '\x03');
		if(key == "comment") body.append("und\0", 4);
		body += value;
		frames += ids.at(key) + SyncSafe(body.size()) + std::string(2, '\0') + body;
	}
	out.write("ID3\x04\0\0", 6) << SyncSafe(frames.size()) << frames;
}

template<typename Function>
Function LameFunction(HMODULE module, const char *name)
{
	const auto proc = GetProcAddress(module, name);
	if(!proc) throw std::runtime_error(std::string("missing LAME export: ") + name);
	return reinterpret_cast<Function>(proc);
}

void EncodeMp3(std::ofstream &out, const std::filesystem::path &root, const ExportOptions &options, const FloatAudio &audio, const CheckRender &check)
{
	// 仅 MP3 任务加载开发副本中的编码器，其他格式可独立使用。
	const std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> library(
		LoadLibraryW((root / "openmpt-lame.dll").c_str()), FreeLibrary);
	if(!library) throw std::runtime_error("cannot load openmpt-lame.dll next to RopRender.exe");
#define ROP_LAME(name) LameFunction<decltype(&name)>(library.get(), #name)
	const auto close = ROP_LAME(lame_close);
	const std::unique_ptr<lame_global_flags, decltype(close)> encoder(ROP_LAME(lame_init)(), close);
	auto *const enc = encoder.get();
	if(!enc) throw std::runtime_error("cannot create LAME encoder");
	ROP_LAME(lame_set_write_id3tag_automatic)(enc, 0);
	if(ROP_LAME(lame_set_num_channels)(enc, audio.channels) < 0
		|| ROP_LAME(lame_set_in_samplerate)(enc, audio.rate) < 0
		|| ROP_LAME(lame_set_out_samplerate)(enc, audio.rate) < 0
		|| ROP_LAME(lame_set_brate)(enc, options.bitrate) < 0
		|| ROP_LAME(lame_set_bWriteVbrTag)(enc, 1) < 0
		|| ROP_LAME(lame_init_params)(enc) < 0)
		throw std::runtime_error("cannot configure LAME encoder");
	WriteId3(out, options.tags);
	const auto firstFrame = out.tellp();
	std::array<unsigned char, 16384> bytes{};
	const auto write = [&](int count)
	{
		if(count < 0) throw std::runtime_error("LAME MP3 encoding failed");
		out.write(reinterpret_cast<const char *>(bytes.data()), count);
	};
	const auto stereo = ROP_LAME(lame_encode_buffer_interleaved_ieee_float);
	const auto mono = ROP_LAME(lame_encode_buffer_ieee_float);
	Feed(audio, check, [&](const float *samples, int count)
	{
		write(audio.channels == 2 ? stereo(enc, samples, count, bytes.data(), static_cast<int>(bytes.size()))
			: mono(enc, samples, samples, count, bytes.data(), static_cast<int>(bytes.size())));
	});
	write(ROP_LAME(lame_encode_flush)(enc, bytes.data(), static_cast<int>(bytes.size())));
	// 回填实际帧数、起始延迟和尾部填充，便于播放器无缝解码。
	const auto size = ROP_LAME(lame_get_lametag_frame)(enc, bytes.data(), bytes.size());
	if(!size || size > bytes.size()) throw std::runtime_error("cannot write LAME info frame");
	out.seekp(firstFrame);
	write(static_cast<int>(size));
#undef ROP_LAME
}

void RequireOpus(int code)
{
	if(code != OPE_OK) throw std::runtime_error(std::string("Opus: ") + ope_strerror(code));
}

void EncodeOpus(std::ofstream &out, const ExportOptions &options, const FloatAudio &audio, const CheckRender &check)
{
	const OpusEncCallbacks callbacks{
		[](void *context, const unsigned char *data, opus_int32 size) -> int
		{
			try
			{
				static_cast<std::ofstream *>(context)->write(reinterpret_cast<const char *>(data), size);
				return 0;
			} catch(...) { return 1; }
		},
		[](void *) -> int { return 0; }
	};
	const std::unique_ptr<OggOpusComments, decltype(&ope_comments_destroy)> comments(ope_comments_create(), ope_comments_destroy);
	if(!comments) throw std::bad_alloc();
	for(const auto &[key, value] : options.tags) RequireOpus(ope_comments_add(comments.get(), key.c_str(), value.c_str()));
	int error = 0;
	const std::unique_ptr<OggOpusEnc, decltype(&ope_encoder_destroy)> enc(
		ope_encoder_create_callbacks(&callbacks, &out, comments.get(), audio.rate, audio.channels, audio.channels > 2 ? 1 : 0, &error),
		ope_encoder_destroy);
	RequireOpus(error);
	if(!enc) throw std::runtime_error("cannot create Opus encoder");
	RequireOpus(ope_encoder_ctl(enc.get(), OPUS_SET_BITRATE(options.bitrate * 1000)));
	Feed(audio, check, [&](const float *samples, int count) { RequireOpus(ope_encoder_write_float(enc.get(), samples, count)); });
	RequireOpus(ope_encoder_drain(enc.get()));
}

struct VorbisState
{
	vorbis_info info{};
	vorbis_comment comments{};
	vorbis_dsp_state dsp{};
	vorbis_block block{};
	ogg_stream_state stream{};

	VorbisState()
	{
		vorbis_info_init(&info);
		vorbis_comment_init(&comments);
	}
	VorbisState(const VorbisState &) = delete;
	VorbisState &operator=(const VorbisState &) = delete;
	~VorbisState()
	{
		ogg_stream_clear(&stream);
		vorbis_block_clear(&block);
		vorbis_dsp_clear(&dsp);
		vorbis_comment_clear(&comments);
		vorbis_info_clear(&info);
	}
};

void EncodeVorbis(std::ofstream &out, const ExportOptions &options, const FloatAudio &audio, const CheckRender &check)
{
	static std::atomic<unsigned> nextSerial{GetTickCount()};
	VorbisState v;
	if(vorbis_encode_init_vbr(&v.info, audio.channels, audio.rate, options.quality * 0.1f)
		|| vorbis_analysis_init(&v.dsp, &v.info) || vorbis_block_init(&v.dsp, &v.block)
		|| ogg_stream_init(&v.stream, static_cast<int>(nextSerial++)))
		throw std::runtime_error("cannot configure Vorbis encoder");
	for(const auto &[key, value] : options.tags) vorbis_comment_add_tag(&v.comments, key.c_str(), value.c_str());
	ogg_packet header{}, comments{}, books{};
	if(vorbis_analysis_headerout(&v.dsp, &v.comments, &header, &comments, &books)
		|| ogg_stream_packetin(&v.stream, &header) || ogg_stream_packetin(&v.stream, &comments) || ogg_stream_packetin(&v.stream, &books))
		throw std::runtime_error("cannot write Vorbis headers");
	bool ended = false;
	auto pages = [&](bool flush)
	{
		ogg_page page{};
		while(flush ? ogg_stream_flush(&v.stream, &page) : ogg_stream_pageout(&v.stream, &page))
		{
			out.write(reinterpret_cast<const char *>(page.header), page.header_len);
			out.write(reinterpret_cast<const char *>(page.body), page.body_len);
			ended = ogg_page_eos(&page) != 0;
		}
	};
	pages(true);
	auto submit = [&](int frames)
	{
		if(vorbis_analysis_wrote(&v.dsp, frames)) throw std::runtime_error("cannot submit Vorbis audio");
		int status = 0;
		while((status = vorbis_analysis_blockout(&v.dsp, &v.block)) == 1)
		{
			if(vorbis_analysis(&v.block, nullptr) || vorbis_bitrate_addblock(&v.block))
				throw std::runtime_error("Vorbis analysis failed");
			ogg_packet packet{};
			int ready = 0;
			while((ready = vorbis_bitrate_flushpacket(&v.dsp, &packet)) == 1)
			{
				if(ogg_stream_packetin(&v.stream, &packet)) throw std::runtime_error("cannot write Ogg packet");
				pages(false);
			}
			if(ready < 0) throw std::runtime_error("cannot flush Vorbis packets");
		}
		if(status < 0) throw std::runtime_error("invalid Vorbis block");
	};
	Feed(audio, check, [&](const float *samples, int count)
	{
		auto **buffer = vorbis_analysis_buffer(&v.dsp, count);
		if(!buffer) throw std::bad_alloc();
		for(uint32_t ch = 0; ch < audio.channels; ++ch)
			for(int i = 0; i < count; ++i) buffer[ch][i] = samples[i * audio.channels + ch];
		submit(count);
	});
	submit(0);
	pages(true);
	if(!ended) throw std::runtime_error("missing Ogg end page");
}

std::string LittleEndian(uint32_t number)
{
	std::string result;
	for(int i = 0; i < 4; ++i, number >>= 8) result += static_cast<char>(number & 255);
	return result;
}
}

void WriteWaveTags(const std::filesystem::path &path, const Tags &tags)
{
	if(tags.empty()) return;
	static const Tags ids{{"title","INAM"},{"artist","IART"},{"album","IPRD"},{"comment","ICMT"}};
	std::string info = "INFO";
	for(const auto &[key, value] : tags)
	{
		info += ids.at(key) + LittleEndian(static_cast<uint32_t>(value.size() + 1)) + value + '\0';
		if(info.size() % 2) info += '\0';
	}
	const auto riffSize = std::filesystem::file_size(path) + info.size();
	if(riffSize > UINT32_MAX) throw std::runtime_error("WAV metadata exceeds RIFF size limit");
	std::fstream file;
	file.exceptions(std::ios::failbit | std::ios::badbit);
	file.open(path, std::ios::in | std::ios::out | std::ios::binary);
	file.seekp(0, std::ios::end);
	file << "LIST" << LittleEndian(static_cast<uint32_t>(info.size())) << info;
	file.seekp(4);
	file << LittleEndian(static_cast<uint32_t>(riffSize));
	file.close();
}

void EncodeLossy(const std::filesystem::path &path, const std::filesystem::path &root, const ExportOptions &options,
	const FloatAudio &audio, const CheckRender &check)
{
	std::ofstream out;
	out.exceptions(std::ios::failbit | std::ios::badbit);
	out.open(path, std::ios::binary);
	if(options.format == "mp3") EncodeMp3(out, root, options, audio, check);
	else if(options.format == "ogg") EncodeVorbis(out, options, audio, check);
	else if(options.format == "opus") EncodeOpus(out, options, audio, check);
	else throw std::invalid_argument("unknown lossy codec");
	out.close();
}
}
