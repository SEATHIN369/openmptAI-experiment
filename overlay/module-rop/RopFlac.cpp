#include "RopFlac.h"

#include <FLAC/stream_decoder.h>
#include <FLAC/stream_encoder.h>
#include <FLAC/metadata.h>
#include <algorithm>
#include <memory>
#include <stdexcept>
#include <string>

namespace rop
{
namespace
{
struct Comparison
{
	const IntegerPcm &pcm;
	size_t position = 0;
	const char *error = nullptr;
	bool validInfo = false;
};

void CheckStreamInfo(const FLAC__StreamDecoder *, const FLAC__StreamMetadata *metadata, void *context) noexcept
{
	if(metadata->type != FLAC__METADATA_TYPE_STREAMINFO) return;
	auto &state = *static_cast<Comparison *>(context);
	const auto &info = metadata->data.stream_info;
	const auto &pcm = state.pcm;
	state.validInfo = info.channels == pcm.channels && info.bits_per_sample == pcm.bits && info.sample_rate == pcm.sampleRate
		&& info.total_samples == pcm.samples.size() / pcm.channels;
}

FLAC__StreamDecoderWriteStatus CompareBlock(const FLAC__StreamDecoder *, const FLAC__Frame *frame,
	const FLAC__int32 *const channels[], void *context) noexcept
{
	auto &state = *static_cast<Comparison *>(context);
	const auto &pcm = state.pcm;
	const auto &header = frame->header;
	if(header.channels != pcm.channels || header.bits_per_sample != pcm.bits || header.sample_rate != pcm.sampleRate
		|| header.blocksize > (pcm.samples.size() - state.position) / pcm.channels)
	{
		state.error = "FLAC frame format or length mismatch";
		return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
	}
	for(uint32_t i = 0; i < header.blocksize; ++i)
	{
		for(uint32_t ch = 0; ch < pcm.channels; ++ch)
		{
			if(channels[ch][i] != pcm.samples[state.position])
			{
				state.error = "FLAC PCM mismatch";
				return FLAC__STREAM_DECODER_WRITE_STATUS_ABORT;
			}
			++state.position;
		}
	}
	return FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
}

void DecoderError(const FLAC__StreamDecoder *, FLAC__StreamDecoderErrorStatus status, void *context) noexcept
{
	static_cast<Comparison *>(context)->error = FLAC__StreamDecoderErrorStatusString[status];
}
}

void EncodeFlac(const std::filesystem::path &path, const IntegerPcm &pcm, unsigned level, const CheckRender &check, const Tags &tags)
{
	const std::unique_ptr<FLAC__StreamMetadata, decltype(&FLAC__metadata_object_delete)> comments(
		tags.empty() ? nullptr : FLAC__metadata_object_new(FLAC__METADATA_TYPE_VORBIS_COMMENT), FLAC__metadata_object_delete);
	auto *block = comments.get();
	const std::unique_ptr<FLAC__StreamEncoder, decltype(&FLAC__stream_encoder_delete)>
		encoder(FLAC__stream_encoder_new(), FLAC__stream_encoder_delete);
	auto *const enc = encoder.get();
	if(!enc || !FLAC__stream_encoder_set_channels(enc, pcm.channels)
		|| !FLAC__stream_encoder_set_sample_rate(enc, pcm.sampleRate)
		|| !FLAC__stream_encoder_set_bits_per_sample(enc, pcm.bits)
		|| !FLAC__stream_encoder_set_compression_level(enc, level)
		|| !FLAC__stream_encoder_set_total_samples_estimate(enc, pcm.samples.size() / pcm.channels))
		throw std::runtime_error("cannot configure FLAC encoder");
	if(!tags.empty())
	{
		if(!block) throw std::bad_alloc();
		for(const auto &[key, value] : tags)
		{
			std::string pair = key + "=" + value;
			FLAC__StreamMetadata_VorbisComment_Entry entry{static_cast<uint32_t>(pair.size()), reinterpret_cast<FLAC__byte *>(pair.data())};
			if(!FLAC__metadata_object_vorbiscomment_append_comment(block, entry, true))
				throw std::runtime_error("cannot write FLAC comment");
		}
		if(!FLAC__stream_encoder_set_metadata(enc, &block, 1)) throw std::runtime_error("cannot set FLAC metadata");
	}
	const auto status = FLAC__stream_encoder_init_file(enc, path.u8string().c_str(), nullptr, nullptr);
	if(status != FLAC__STREAM_ENCODER_INIT_STATUS_OK)
		throw std::runtime_error(FLAC__StreamEncoderInitStatusString[status]);
	constexpr size_t blockFrames = 4096;
	const size_t frames = pcm.samples.size() / pcm.channels;
	for(size_t start = 0; start < frames; start += blockFrames)
	{
		check();
		const auto count = static_cast<uint32_t>(std::min(blockFrames, frames - start));
		if(!FLAC__stream_encoder_process_interleaved(enc, pcm.samples.data() + start * pcm.channels, count))
			throw std::runtime_error(FLAC__stream_encoder_get_resolved_state_string(enc));
	}
	if(!FLAC__stream_encoder_finish(enc)) throw std::runtime_error("cannot finish FLAC file");
}

void VerifyFlac(const std::filesystem::path &path, const IntegerPcm &pcm, const CheckRender &check)
{
	Comparison state{pcm};
	const std::unique_ptr<FLAC__StreamDecoder, decltype(&FLAC__stream_decoder_delete)>
		decoder(FLAC__stream_decoder_new(), FLAC__stream_decoder_delete);
	auto *const dec = decoder.get();
	if(!dec || !FLAC__stream_decoder_set_md5_checking(dec, true)) throw std::runtime_error("cannot configure FLAC decoder");
	const auto status = FLAC__stream_decoder_init_file(dec, path.u8string().c_str(), CompareBlock, CheckStreamInfo, DecoderError, &state);
	if(status != FLAC__STREAM_DECODER_INIT_STATUS_OK)
		throw std::runtime_error(FLAC__StreamDecoderInitStatusString[status]);
	if(!FLAC__stream_decoder_process_until_end_of_metadata(dec) || state.error || !state.validInfo)
		throw std::runtime_error("FLAC metadata verification failed");
	while(FLAC__stream_decoder_get_state(dec) != FLAC__STREAM_DECODER_END_OF_STREAM)
	{
		check();
		const bool ok = FLAC__stream_decoder_process_single(dec);
		if(state.error) throw std::runtime_error(std::string(state.error) + " at sample " + std::to_string(state.position));
		if(!ok) throw std::runtime_error(FLAC__stream_decoder_get_resolved_state_string(dec));
	}
	if(!FLAC__stream_decoder_finish(dec) || state.position != pcm.samples.size())
		throw std::runtime_error("FLAC checksum or decoded sample count mismatch");
}
}
