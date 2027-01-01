#include "RopStem.h"
#include "RopFlac.h"

#include <libopenmpt.h>
#include <libopenmpt_ext.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace rop
{
namespace
{
uint32_t ReadOption(const Json &params, const char *name, uint32_t fallback, uint32_t minimum, uint32_t maximum)
{
	if(!params.contains(name)) return fallback;
	const auto &value = params.at(name);
	if(!value.is_number_integer() || value < minimum || value > maximum)
		throw std::invalid_argument(std::string(name) + " must be an integer in " + std::to_string(minimum) + ".." + std::to_string(maximum));
	return value.get<uint32_t>();
}

void WriteU32(std::ostream &stream, uint32_t value)
{
	const std::array<char, 4> bytes{char(value), char(value >> 8), char(value >> 16), char(value >> 24)};
	stream.write(bytes.data(), bytes.size());
}

class FloatWave
{
public:
	FloatWave(const std::filesystem::path &path, uint32_t rate)
		: path_(path), stream_(path, std::ios::binary), rate_(rate)
	{
		if(!stream_) throw std::runtime_error("cannot create stem WAV");
		stream_.write("RIFF", 4); WriteU32(stream_, 0); stream_.write("WAVEfmt ", 8); WriteU32(stream_, 16);
		const uint16_t format{3}, channels{2}, bits{32}, align{8};
		stream_.write(reinterpret_cast<const char *>(&format), 2); stream_.write(reinterpret_cast<const char *>(&channels), 2);
		WriteU32(stream_, rate); WriteU32(stream_, rate * align); stream_.write(reinterpret_cast<const char *>(&align), 2);
		stream_.write(reinterpret_cast<const char *>(&bits), 2); stream_.write("data", 4); WriteU32(stream_, 0);
	}
	FloatWave(const FloatWave &) = delete;
	~FloatWave()
	{
		if(stream_.is_open()) stream_.close();
	}
	void Write(const float *samples, size_t frames)
	{
		const auto bytes = frames * 2 * sizeof(float);
		stream_.write(reinterpret_cast<const char *>(samples), static_cast<std::streamsize>(bytes));
		dataBytes_ += bytes;
		frames_ += frames;
	}
	uint64_t Finish()
	{
		stream_.flush();
		const auto fileSize = static_cast<uint64_t>(stream_.tellp());
		if(dataBytes_ > std::numeric_limits<uint32_t>::max() || fileSize < 8 || fileSize - 8 > std::numeric_limits<uint32_t>::max())
			throw std::runtime_error("stem WAV exceeds RIFF size limit");
		stream_.seekp(4); WriteU32(stream_, static_cast<uint32_t>(fileSize - 8));
		stream_.seekp(40); WriteU32(stream_, static_cast<uint32_t>(dataBytes_));
		stream_.close();
		return frames_;
	}
	const std::filesystem::path &path() const noexcept { return path_; }

private:
	std::filesystem::path path_;
	std::ofstream stream_;
	uint32_t rate_;
	uint64_t dataBytes_{0}, frames_{0};
};

using ModuleExtPtr = std::unique_ptr<openmpt_module_ext, decltype(&openmpt_module_ext_destroy)>;

ModuleExtPtr OpenModule(const std::vector<uint8_t> &data, int32_t subsong)
{
	int error = 0;
	const char *message = nullptr;
	ModuleExtPtr module(openmpt_module_ext_create_from_memory(data.data(), data.size(), nullptr, nullptr, nullptr, nullptr, &error, &message, nullptr), openmpt_module_ext_destroy);
	if(!module) throw std::runtime_error(std::string("libopenmpt cannot open module: ") + (message ? message : std::to_string(error)));
	const auto base = openmpt_module_ext_get_module(module.get());
	if(!base || (subsong >= 0 && !openmpt_module_select_subsong(base, subsong))) throw std::runtime_error("invalid stem subsong");
	openmpt_module_set_repeat_count(base, 0);
	return module;
}

std::vector<uint8_t> ReadFile(const std::filesystem::path &path)
{
	std::ifstream stream(path, std::ios::binary);
	if(!stream) throw std::runtime_error("cannot open stem input module");
	const auto size = std::filesystem::file_size(path);
	std::vector<uint8_t> data(static_cast<size_t>(size));
	if(!stream.read(reinterpret_cast<char *>(data.data()), static_cast<std::streamsize>(data.size()))) throw std::runtime_error("cannot read stem input module");
	return data;
}

std::vector<int32_t> SelectChannels(const Json &params, int32_t count)
{
	if(count <= 0 || count > 256) throw std::runtime_error("invalid module channel count");
	if(!params.contains("channels") || params.at("channels") == "all")
	{
		std::vector<int32_t> all(static_cast<size_t>(count));
		for(int32_t i = 0; i < count; ++i) all[static_cast<size_t>(i)] = i;
		return all;
	}
	const auto &value = params.at("channels");
	if(!value.is_array() || value.empty() || value.size() > static_cast<size_t>(count)) throw std::invalid_argument("channels must be all or a non-empty array");
	std::vector<int32_t> result;
	for(const auto &item : value)
	{
		if(!item.is_number_integer() || item < 0 || item >= count) throw std::invalid_argument("stem channel is out of range");
		const auto channel = item.get<int32_t>();
		if(std::find(result.begin(), result.end(), channel) != result.end()) throw std::invalid_argument("duplicate stem channel");
		result.push_back(channel);
	}
	return result;
}

std::vector<std::string> SelectFormats(const Json &params)
{
	if(!params.contains("formats")) return {"wav"};
	const auto &value = params.at("formats");
	if(!value.is_array() || value.empty() || value.size() > 2) throw std::invalid_argument("formats must contain wav and/or flac");
	std::vector<std::string> formats;
	for(const auto &item : value)
	{
		if(!item.is_string()) throw std::invalid_argument("stem format must be a string");
		const auto format = item.get<std::string>();
		if(format != "wav" && format != "flac") throw std::invalid_argument("stem format must be wav or flac");
		if(std::find(formats.begin(), formats.end(), format) != formats.end()) throw std::invalid_argument("duplicate stem format");
		formats.push_back(format);
	}
	return formats;
}
}

Json RenderStems(const Json &params, const StemCheck &check, const StemProgress &progress, const StemLog &log)
{
	if(!params.is_object() || !params.contains("input") || !params.at("input").is_string() || params.at("input").get<std::string>().empty())
		throw std::invalid_argument("render.stems requires input");
	if(!params.contains("outputDirectory") || !params.at("outputDirectory").is_string() || params.at("outputDirectory").get<std::string>().empty())
		throw std::invalid_argument("render.stems requires outputDirectory");
	const auto input = std::filesystem::absolute(std::filesystem::u8path(params.at("input").get<std::string>()));
	const auto directory = std::filesystem::absolute(std::filesystem::u8path(params.at("outputDirectory").get<std::string>()));
	if(!std::filesystem::is_regular_file(input)) throw std::runtime_error("stem input module does not exist");
	if(std::filesystem::exists(directory)) throw std::runtime_error("stem outputDirectory must be new");
	const uint32_t rate = ReadOption(params, "samplerate", 48000, 8000, 192000);
	const int32_t subsong = params.value("subsong", 0);
	if(subsong < -1) throw std::invalid_argument("subsong must be -1 or greater");
	if(subsong < 0) throw std::invalid_argument("render.stems requires one explicit subsong");
	const auto data = ReadFile(input);
	const auto probe = OpenModule(data, subsong);
	const auto probeBase = openmpt_module_ext_get_module(probe.get());
	const auto channels = SelectChannels(params, openmpt_module_get_num_channels(probeBase));
	const auto formats = SelectFormats(params);
	const auto duration = openmpt_module_get_duration_seconds(probeBase);
	std::filesystem::create_directories(directory);
	Json::array_t outputs;
	try
	{
	for(size_t index = 0; index < channels.size(); ++index)
	{
		check();
		const int32_t selected = channels[index];
		const auto name = openmpt_module_get_channel_name(probeBase, selected);
		const auto path = directory / (std::string("stem-") + (selected < 9 ? "0" : "") + std::to_string(selected + 1) + ".wav");
		const auto temporary = path.wstring() + L".part";
		const auto module = OpenModule(data, subsong);
		const auto base = openmpt_module_ext_get_module(module.get());
		openmpt_module_ext_interface_interactive interactive{};
		if(!openmpt_module_ext_get_interface(module.get(), LIBOPENMPT_EXT_C_INTERFACE_INTERACTIVE, &interactive, sizeof(interactive)) || !interactive.set_channel_mute_status)
			throw std::runtime_error("libopenmpt channel mute interface is unavailable");
		const int32_t count = openmpt_module_get_num_channels(base);
		for(int32_t channel = 0; channel < count; ++channel)
			if(!interactive.set_channel_mute_status(module.get(), channel, channel != selected)) throw std::runtime_error("cannot set stem channel mute");
		FloatWave wave(temporary, rate);
		std::array<float, 8192 * 2> buffer{};
		std::vector<int32_t> pcmSamples;
		if(std::find(formats.begin(), formats.end(), "flac") != formats.end()) pcmSamples.reserve(8192 * 2);
		uint64_t frames = 0;
		for(;;)
		{
			check();
			const auto rendered = openmpt_module_read_interleaved_float_stereo(base, static_cast<int32_t>(rate), 8192, buffer.data());
			if(!rendered) break;
			wave.Write(buffer.data(), rendered);
			if(!pcmSamples.empty() || std::find(formats.begin(), formats.end(), "flac") != formats.end())
				for(size_t sample = 0; sample < rendered * 2; ++sample)
				{
					const double value = std::clamp(double(buffer[sample]), -1.0, 1.0) * 8388608.0;
					pcmSamples.push_back(std::min<int32_t>(8388607, static_cast<int32_t>(std::round(value))));
				}
			frames += rendered;
		}
		wave.Finish();
		std::filesystem::rename(temporary, path);
		Json::array_t files;
		if(std::find(formats.begin(), formats.end(), "wav") != formats.end())
			files.push_back({{"format","wav"},{"output",path.u8string()},{"bytes",std::filesystem::file_size(path)}});
		if(std::find(formats.begin(), formats.end(), "flac") != formats.end())
		{
			const auto flacPath = directory / (std::string("stem-") + (selected < 9 ? "0" : "") + std::to_string(selected + 1) + ".flac");
			rop::IntegerPcm pcm{rate, 2, 24, std::move(pcmSamples)};
			rop::EncodeFlac(flacPath, pcm, 8, check);
			rop::VerifyFlac(flacPath, pcm, check);
			files.push_back({{"format","flac"},{"output",flacPath.u8string()},{"bytes",std::filesystem::file_size(flacPath)},
				{"verification",{{"method","decoded_pcm"},{"passed",true},{"samplesCompared",pcm.samples.size()}}}});
		}
		outputs.push_back({{"channel",selected},{"name",name ? name : ""},{"output",path.u8string()},{"sampleRate",rate},{"channels",2},{"frames",frames},{"durationSeconds",double(frames) / rate},{"formats",formats},{"files",files}});
		log({{"event","stem_complete"},{"channel",selected},{"output",path.u8string()},{"frames",frames}});
		progress(double(index + 1) / channels.size());
	}
	} catch(...)
	{
		std::error_code ignored;
		std::filesystem::remove_all(directory, ignored);
		throw;
	}
	return {{"status","completed"},{"engine","libopenmpt"},{"input",input.u8string()},{"subsong",subsong},{"channelCount",openmpt_module_get_num_channels(probeBase)},{"selectedChannels",channels},{"sourceDurationSeconds",duration},{"outputs",outputs}};
}
}
