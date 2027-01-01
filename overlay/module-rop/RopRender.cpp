#include <windows.h>
#include "RopFlac.h"
#include "RopStem.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <complex>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <limits>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

using Json = nlohmann::json;
namespace fs = std::filesystem;

namespace
{
std::mutex g_jobsMutex;
struct JobState
{
	std::mutex mutex;
	std::string jobId;
	std::string status = "queued";
	double progress = 0.0;
	Json output = nullptr;
	Json error = nullptr;
	Json review = nullptr;
	std::string updatedAt;
	bool cancelRequested = false;
	HANDLE process = nullptr;
};
std::unordered_map<std::string, std::shared_ptr<JobState>> g_jobs;
std::vector<std::thread> g_workers;
std::mutex g_logMutex;
fs::path g_logPath;
uint64_t g_nextJobId = 1;

std::string NewJobId()
{
	std::lock_guard lock(g_jobsMutex);
	return "render-" + std::to_string(g_nextJobId++);
}

std::string NowUtc()
{
	const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
	std::tm utc{};
	gmtime_s(&utc, &now);
	std::ostringstream text;
	text << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
	return text.str();
}

std::shared_ptr<JobState> NewJob()
{
	const auto job = std::make_shared<JobState>();
	job->jobId = NewJobId();
	job->updatedAt = NowUtc();
	std::lock_guard lock(g_jobsMutex);
	g_jobs[job->jobId] = job;
	return job;
}

void SetJob(const std::shared_ptr<JobState> &job, const std::string &status, double progress, const Json &output = Json(nullptr), const Json &error = Json(nullptr))
{
	std::lock_guard lock(job->mutex);
	job->status = status;
	job->progress = progress;
	job->output = output;
	job->error = error;
	job->updatedAt = NowUtc();
}

Json JobSnapshot(const std::shared_ptr<JobState> &job)
{
	std::lock_guard lock(job->mutex);
	return {{"jobId",job->jobId},{"status",job->status},{"progress",job->progress},{"output",job->output},{"error",job->error},{"review",job->review},{"updatedAt",job->updatedAt}};
}

std::shared_ptr<JobState> FindJob(const std::string &jobId)
{
	std::lock_guard lock(g_jobsMutex);
	const auto found = g_jobs.find(jobId);
	if(found == g_jobs.end()) throw std::out_of_range("unknown jobId");
	return found->second;
}

std::shared_ptr<JobState> JobFromParams(const Json &params, const char *method)
{
	if(!params.is_object() || !params.contains("jobId") || !params["jobId"].is_string() || params["jobId"].get<std::string>().empty())
		throw std::invalid_argument(std::string(method) + " requires jobId");
	return FindJob(params["jobId"].get<std::string>());
}

Json GetJob(const Json &params)
{
	return JobSnapshot(JobFromParams(params, "render.status"));
}

Json CancelJob(const Json &params)
{
	const auto job = JobFromParams(params, "render.cancel");
	std::lock_guard lock(job->mutex);
	const bool active = job->status == "queued" || job->status == "running";
	if(active)
	{
		job->cancelRequested = true;
		if(job->process) TerminateProcess(job->process, 125);
	}
	return {{"jobId",job->jobId},{"status",job->status},{"cancelled",active}};
}

Json ReviewJob(const Json &params)
{
	const auto job = JobFromParams(params, "render.review");
	Json output;
	{
		std::lock_guard lock(job->mutex);
		if(job->status != "completed") throw std::runtime_error("render.review requires completed job");
		output = job->output;
	}
	if(!output.is_object() || !output.contains("analysis") || !output["analysis"].is_object()) throw std::runtime_error("render.review analysis is unavailable");
	const Json &analysis = output["analysis"];
	Json::array_t checks, recommendations;
	int warnings = 0, failures = 0;
	auto addCheck = [&](const std::string &id, bool pass, bool warning, const Json &measured, const Json &threshold, const std::string &message, const std::string &recommendation)
	{
		const std::string state = pass ? "pass" : (warning ? "warn" : "fail");
		if(state == "warn") ++warnings;
		if(state == "fail") ++failures;
		checks.push_back({{"id",id},{"status",state},{"measured",measured},{"threshold",threshold},{"message",message}});
		if(!pass && !recommendation.empty()) recommendations.push_back(recommendation);
	};
	const double clippingRatio = analysis.value("clipping", Json::object()).value("ratio", 0.0);
	addCheck("clipping", clippingRatio <= 0.001, clippingRatio <= 0.01, clippingRatio, 0.001, clippingRatio <= 0.001 ? "削波比例在目标范围内" : "检测到削波比例", "检查过载声部并降低总电平");
	const double silenceRatio = analysis.value("silence", Json::object()).value("ratio", 0.0);
	addCheck("silence", silenceRatio <= 0.5, silenceRatio <= 0.8, silenceRatio, 0.5, silenceRatio <= 0.5 ? "静音比例在目标范围内" : "静音段占比较高", "检查主题连接和序列中的空段");
	const double balance = std::abs(analysis.value("channelBalance", Json::object()).value("differenceDb", 0.0));
	addCheck("channelBalance", balance <= 3.0, balance <= 6.0, balance, 3.0, balance <= 3.0 ? "声道平衡正常" : "声道电平存在偏差", "检查声像、插件输出和采样声道");
	const double dynamicRange = analysis.value("dynamicRangeDb", 0.0);
	addCheck("dynamicRange", dynamicRange >= 6.0, dynamicRange >= 3.0, dynamicRange, 6.0, dynamicRange >= 6.0 ? "动态范围充足" : "动态范围偏小", "检查压缩、限制器和总线增益");
	const double integrated = analysis.value("loudness", Json::object()).value("integratedDbfs", -120.0);
	addCheck("loudness", integrated >= -30.0 && integrated <= -6.0, integrated >= -40.0 && integrated <= -3.0, integrated, {{"minDbfs",-30.0},{"maxDbfs",-6.0}}, integrated < -30.0 ? "整体电平偏低" : (integrated > -6.0 ? "整体电平偏高" : "整体电平在目标范围内"), "调整总线增益并重新检查峰值");
	const double dominantFrequency = analysis.value("spectrum", Json::object()).value("dominantFrequencyHz", 0.0);
	addCheck("spectrum", dominantFrequency > 0.0, dominantFrequency > 0.0, dominantFrequency, 0.0, dominantFrequency > 0.0 ? "频谱摘要有效" : "频谱摘要为空", "检查渲染文件是否包含有效音频数据");
	const int score = std::max(0, 100 - warnings * 10 - failures * 30);
	Json review = {{"jobId",job->jobId},{"status","reviewed"},{"passed",failures == 0},{"score",score},{"warnings",warnings},{"failures",failures},{"checks",checks},{"recommendations",recommendations},{"reviewedAt",NowUtc()}};
	{
		std::lock_guard lock(job->mutex);
		job->review = review;
		job->updatedAt = review["reviewedAt"];
	}
	return review;
}

void WriteLog(std::ofstream &log, const Json &event)
{
	std::lock_guard lock(g_logMutex);
	log << event.dump() << '\n';
	log.flush();
}

Json ReadLogs(const Json &params)
{
	if(!params.is_object()) throw std::invalid_argument("render.logs params must be an object");
	const uint32_t cursor = params.value("cursor", 0u);
	const uint32_t limit = params.value("limit", 100u);
	if(limit == 0 || limit > 1000) throw std::invalid_argument("render.logs limit must be 1..1000");
	if(params.contains("jobId") && !params["jobId"].is_string()) throw std::invalid_argument("render.logs jobId must be a string");
	if(params.contains("event") && !params["event"].is_string()) throw std::invalid_argument("render.logs event must be a string");
	const std::string jobId = params.value("jobId", "");
	const std::string event = params.value("event", "");
	std::ifstream file(g_logPath);
	if(!file) throw std::runtime_error("unable to open render log");
	Json::array_t events;
	std::vector<uint32_t> positions;
	std::string line;
	uint32_t position = 0;
	while(std::getline(file, line))
	{
		if(position++ < cursor) continue;
		const Json item = Json::parse(line, nullptr, false);
		if(item.is_discarded() || !item.is_object()) continue;
		if(!jobId.empty() && item.value("jobId", "") != jobId) continue;
		if(!event.empty() && item.value("event", "") != event) continue;
		events.push_back(item);
		positions.push_back(position - 1);
		if(events.size() > limit) break;
	}
	const bool hasMore = events.size() > limit;
	if(hasMore)
	{
		events.erase(events.begin() + limit, events.end());
		positions.resize(limit);
	}
	const uint32_t nextCursor = hasMore ? positions.back() + 1 : position;
	return {{"cursor",cursor},{"nextCursor",nextCursor},{"hasMore",hasMore},{"events",events}};
}

std::wstring QuoteArg(const std::wstring &value)
{
	std::wstring result = L"\"";
	for(size_t slash = 0; slash < value.size(); ++slash)
	{
		if(value[slash] == L'\\')
		{
			size_t count = 0;
			while(slash + count < value.size() && value[slash + count] == L'\\') ++count;
			if(slash + count == value.size()) result.append(count * 2, L'\\');
			else result.append(count, L'\\');
			slash += count - 1;
			continue;
		}
		if(value[slash] == L'"') result.append(L"\\\\\"");
		else result.push_back(value[slash]);
	}
	result += L"\"";
	return result;
}

std::wstring Utf16(const std::string &value)
{
	if(value.empty()) return {};
	const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0);
	if(size <= 0) throw std::runtime_error("input must be UTF-8");
	std::wstring result(size, L'\0');
	MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), size);
	return result;
}

std::string Utf8(const std::wstring &value)
{
	if(value.empty()) return {};
	const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
	if(size <= 0) throw std::runtime_error("path cannot be converted to UTF-8");
	std::string result(size, '\0');
	WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), size, nullptr, nullptr);
	return result;
}

uint32_t ReadU32(const std::vector<uint8_t> &data, size_t offset)
{
	if(offset + 4 > data.size()) throw std::runtime_error("invalid WAV header");
	return uint32_t(data[offset]) | (uint32_t(data[offset + 1]) << 8) | (uint32_t(data[offset + 2]) << 16) | (uint32_t(data[offset + 3]) << 24);
}

struct WavInfo
{
	std::vector<uint8_t> data;
	uint16_t format = 0;
	uint32_t sampleRate = 0, channels = 0, bits = 0, dataBytes = 0;
	size_t dataOffset = 0;
};

WavInfo LoadWav(const fs::path &path)
{
	std::ifstream file(path, std::ios::binary);
	if(!file) throw std::runtime_error("cannot open rendered WAV");
	WavInfo wav;
	wav.data.resize(static_cast<size_t>(fs::file_size(path)));
	if(!file.read(reinterpret_cast<char *>(wav.data.data()), static_cast<std::streamsize>(wav.data.size())))
		throw std::runtime_error("incomplete WAV read");
	if(wav.data.size() < 44 || std::string(reinterpret_cast<const char *>(wav.data.data()), 4) != "RIFF" || std::string(reinterpret_cast<const char *>(wav.data.data() + 8), 4) != "WAVE")
		throw std::runtime_error("renderer output is not RIFF/WAVE");
	for(size_t pos = 12; pos + 8 <= wav.data.size();)
	{
		const std::string id(reinterpret_cast<const char *>(wav.data.data() + pos), 4);
		const uint32_t size = ReadU32(wav.data, pos + 4);
		const size_t begin = pos + 8;
		if(begin + size > wav.data.size()) throw std::runtime_error("invalid WAV chunk");
		if(id == "fmt " && size >= 16)
		{
			wav.format = uint16_t(wav.data[begin]) | (uint16_t(wav.data[begin + 1]) << 8);
			wav.channels = uint32_t(wav.data[begin + 2]) | (uint32_t(wav.data[begin + 3]) << 8);
			wav.sampleRate = ReadU32(wav.data, begin + 4);
			wav.bits = uint32_t(wav.data[begin + 14]) | (uint32_t(wav.data[begin + 15]) << 8);
		} else if(id == "data") { wav.dataOffset = begin; wav.dataBytes = size; }
		pos = begin + size + (size & 1u);
	}
	if(!wav.sampleRate || !wav.channels || !wav.bits || !wav.dataBytes || !wav.dataOffset) throw std::runtime_error("WAV metadata is incomplete");
	return wav;
}

Json AudioInfo(const WavInfo &wav)
{
	const uint32_t bytesPerFrame = wav.channels * ((wav.bits + 7) / 8);
	const uint64_t frames = bytesPerFrame ? wav.dataBytes / bytesPerFrame : 0;
	return {{"bytes",wav.data.size()}, {"sampleRate",wav.sampleRate}, {"channels",wav.channels}, {"bits",wav.bits},
		{"frames",frames}, {"durationSeconds",double(frames) / wav.sampleRate}};
}

double Dbfs(double value)
{
	return 20.0 * std::log10(std::max(value, 1.0e-12));
}

int OptionInt(const Json &item, const char *name, int fallback, int low, int high)
{
	if(!item.contains(name)) return fallback;
	const auto &value = item.at(name);
	if(!value.is_number_integer() || value < low || value > high)
		throw std::invalid_argument(std::string(name) + " must be an integer in " + std::to_string(low) + ".." + std::to_string(high));
	return value.get<int>();
}

void MergeTags(rop::Tags &tags, const Json &params)
{
	if(!params.contains("metadata")) return;
	const auto &metadata = params.at("metadata");
	if(!metadata.is_object()) throw std::invalid_argument("metadata must be an object");
	for(const auto &[name, value] : metadata.items())
	{
		if(name != "title" && name != "artist" && name != "album" && name != "comment")
			throw std::invalid_argument("unsupported metadata field: " + name);
		if(!value.is_string()) throw std::invalid_argument(name + " must be a string");
		const auto &text = value.get_ref<const std::string &>();
		if(text.size() > 65535 || text.find('\0') != std::string::npos)
			throw std::invalid_argument(name + " is too long or contains NUL");
		if(text.empty()) tags.erase(name);
		else tags[name] = text;
	}
}

rop::ExportOptions ParseOutput(const Json &item, const rop::Tags &common, int rate, int channels)
{
	if(!item.is_object() || !item.contains("output") || !item.at("output").is_string())
		throw std::invalid_argument("missing output");
	const auto path = item.at("output").get<std::string>();
	if(path.empty() || path.find('\0') != std::string::npos) throw std::invalid_argument("invalid output path");
	rop::ExportOptions result;
	result.output = fs::absolute(Utf16(path)).lexically_normal();
	if(result.output.relative_path().wstring().find(L':') != std::wstring::npos)
		throw std::invalid_argument("invalid output path");
	result.tags = common;
	MergeTags(result.tags, item);
	const auto extension = result.output.extension().wstring();
	for(const auto *type : {"flac","wav","mp3","ogg","opus"})
		if(_wcsicmp(extension.c_str(), Utf16(std::string(".") + type).c_str()) == 0) result.format = type;
	const auto &format = result.format;
	if(format.empty()) throw std::invalid_argument("output must end in .wav, .flac, .mp3, .ogg or .opus");
	if(item.contains("format") && item.at("format") != format) throw std::invalid_argument("format must match output extension");
	if(format != "flac" && (item.contains("bitDepth") || item.contains("compressionLevel")))
		throw std::invalid_argument("bitDepth and compressionLevel require FLAC");
	if(format != "mp3" && format != "opus" && item.contains("bitrateKbps"))
		throw std::invalid_argument("bitrateKbps requires MP3 or Opus");
	if(format != "ogg" && item.contains("quality")) throw std::invalid_argument("quality requires Ogg Vorbis");
	if(format == "flac")
	{
		result.bits = OptionInt(item, "bitDepth", 24, 16, 24);
		if(result.bits != 16 && result.bits != 24) throw std::invalid_argument("FLAC bitDepth must be 16 or 24");
		result.level = OptionInt(item, "compressionLevel", 5, 0, 8);
	} else if(format == "mp3")
	{
		if(channels > 2 || (rate != 32000 && rate != 44100 && rate != 48000))
			throw std::invalid_argument("MP3 requires mono/stereo at 32000, 44100 or 48000 Hz");
		result.bitrate = OptionInt(item, "bitrateKbps", 192, 32, 320);
		constexpr int rates[] = {32,40,48,56,64,80,96,112,128,160,192,224,256,320};
		if(!std::binary_search(std::begin(rates), std::end(rates), result.bitrate))
			throw std::invalid_argument("unsupported MP3 CBR bitrateKbps");
	} else if(format == "opus")
	{
		result.bitrate = OptionInt(item, "bitrateKbps", 128, 6, 256 * std::min(channels, 2));
	} else if(format == "ogg")
	{
		result.quality = OptionInt(item, "quality", 6, -1, 10);
	}
	return result;
}

std::vector<rop::ExportOptions> ParseOutputs(const Json &params, const fs::path &input, int rate, int channels)
{
	std::vector<rop::ExportOptions> outputs;
	if(params.contains("outputs"))
	{
		for(const auto *field : {"output","format","bitDepth","compressionLevel","quality","bitrateKbps"})
			if(params.contains(field)) throw std::invalid_argument(std::string(field) + " belongs inside outputs");
		const auto &items = params.at("outputs");
		if(!items.is_array() || items.empty() || items.size() > 16)
			throw std::invalid_argument("outputs must contain 1..16 items");
		rop::Tags tags;
		MergeTags(tags, params);
		for(const auto &item : items)
		{
			for(const auto &[key, value] : item.items())
				if(key != "output" && key != "format" && key != "bitDepth" && key != "compressionLevel"
					&& key != "quality" && key != "bitrateKbps" && key != "metadata")
					throw std::invalid_argument("unknown output option: " + key);
			outputs.push_back(ParseOutput(item, tags, rate, channels));
		}
	} else outputs.push_back(ParseOutput(params, {}, rate, channels));

	for(size_t i = 0; i < outputs.size(); ++i)
	{
		const auto &path = outputs[i].output;
		const bool exists = fs::exists(path);
		if(exists && (!fs::is_regular_file(path) || fs::equivalent(input, path) || fs::equivalent(g_logPath, path)))
			throw std::invalid_argument("output conflicts with input, log or directory");
		const auto canonical = fs::weakly_canonical(path);
		for(size_t j = 0; j < i; ++j)
		{
			const auto &other = outputs[j].output;
			if(_wcsicmp(canonical.c_str(), fs::weakly_canonical(other).c_str()) == 0
				|| (exists && fs::exists(other) && fs::equivalent(path, other)))
				throw std::invalid_argument("duplicate output path");
		}
	}
	return outputs;
}

rop::IntegerPcm Quantize(const WavInfo &wav, uint32_t bits, uint64_t &overRange, const rop::CheckRender &check)
{
	if(wav.format != 3 || wav.bits != 32 || wav.dataBytes % (sizeof(float) * wav.channels) != 0)
		throw std::runtime_error("FLAC requires complete float32 WAV frames");
	rop::IntegerPcm pcm{wav.sampleRate, wav.channels, bits, {}};
	const int32_t scale = 1 << (bits - 1);
	const size_t count = wav.dataBytes / sizeof(float);
	pcm.samples.reserve(count);
	for(size_t i = 0; i < count; ++i)
	{
		if(i % 65536 == 0) check();
		float sample{};
		std::memcpy(&sample, wav.data.data() + wav.dataOffset + i * sizeof(float), sizeof(float));
		if(!std::isfinite(sample)) throw std::runtime_error("non-finite float sample");
		if(std::abs(sample) > 1.0f) ++overRange;
		const double value = std::clamp(double(sample), -1.0, 1.0) * scale;
		pcm.samples.push_back(std::min(scale - 1, static_cast<int32_t>(std::round(value))));
	}
	return pcm;
}

Json AnalyzeAudio(const WavInfo &wav, const rop::CheckRender &check, const rop::IntegerPcm *pcm = nullptr)
{
	if(wav.format != 1 && wav.format != 3) throw std::runtime_error("unsupported WAV sample format");
	const uint32_t bytesPerSample = (wav.bits + 7) / 8;
	const uint32_t bytesPerFrame = wav.channels * bytesPerSample;
	const uint64_t frames = bytesPerFrame ? wav.dataBytes / bytesPerFrame : 0;
	if(!frames || (pcm ? frames * wav.channels != pcm->samples.size() : wav.dataOffset + frames * bytesPerFrame > wav.data.size()))
		throw std::runtime_error("audio data is incomplete");
	std::vector<double> peaks(wav.channels, 0.0), sums(wav.channels, 0.0);
	uint64_t clippedSamples = 0;
	uint64_t silentFrames = 0;
	uint64_t silenceStart = std::numeric_limits<uint64_t>::max();
	const uint64_t minimumSilenceFrames = std::max<uint64_t>(1, wav.sampleRate / 10);
	Json::array_t silenceSegments;
	const uint64_t spectrumFrames = std::min<uint64_t>(frames, 8192);
	std::vector<double> monoSamples;
	monoSamples.reserve(static_cast<size_t>(spectrumFrames));
	std::vector<double> monoSquares;
	monoSquares.reserve(static_cast<size_t>(frames));
	const double pcmScale = pcm ? double(1 << (pcm->bits - 1)) : 1.0;
	auto readSample = [&](size_t index)
	{
		if(pcm) return pcm->samples[index] / pcmScale;
		const size_t offset = wav.dataOffset + index * bytesPerSample;
		if(wav.format == 3 && wav.bits == 32)
		{
			float sample = 0.0f;
			std::memcpy(&sample, wav.data.data() + offset, sizeof(sample));
			return std::isfinite(sample) ? double(sample) : 0.0;
		}
		if(wav.bits == 16)
		{
			const int16_t value = int16_t(uint16_t(wav.data[offset]) | (uint16_t(wav.data[offset + 1]) << 8));
			return double(value) / 32768.0;
		}
		if(wav.bits == 24)
		{
			int32_t value = int32_t(wav.data[offset]) | (int32_t(wav.data[offset + 1]) << 8) | (int32_t(wav.data[offset + 2]) << 16);
			if(value & 0x00800000) value |= 0xff000000;
			return double(value) / 8388608.0;
		}
		if(wav.bits == 32)
		{
			const int32_t value = int32_t(ReadU32(wav.data, offset));
			return double(value) / 2147483648.0;
		}
		throw std::runtime_error("unsupported WAV bit depth");
	};
	for(uint64_t frame = 0; frame < frames; ++frame)
	{
		if(frame % 65536 == 0) check();
		bool silent = true;
		double mono = 0.0;
		for(uint32_t channel = 0; channel < wav.channels; ++channel)
		{
			const double sample = readSample(size_t(frame * wav.channels + channel));
			mono += sample;
			const double magnitude = std::abs(sample);
			peaks[channel] = std::max(peaks[channel], magnitude);
			sums[channel] += sample * sample;
			if(magnitude >= 0.999) ++clippedSamples;
			if(magnitude >= 1.0e-4) silent = false;
		}
		mono /= wav.channels;
		monoSquares.push_back(mono * mono);
		if(frame < spectrumFrames)
			monoSamples.push_back(mono);
		if(silent)
		{
			++silentFrames;
			if(silenceStart == std::numeric_limits<uint64_t>::max()) silenceStart = frame;
		} else if(silenceStart != std::numeric_limits<uint64_t>::max())
		{
			const uint64_t length = frame - silenceStart;
			if(length >= minimumSilenceFrames && silenceSegments.size() < 128) silenceSegments.push_back({{"startFrame",silenceStart},{"frames",length},{"durationSeconds",double(length) / wav.sampleRate}});
			silenceStart = std::numeric_limits<uint64_t>::max();
		}
	}
	if(silenceStart != std::numeric_limits<uint64_t>::max())
	{
		const uint64_t length = frames - silenceStart;
		if(length >= minimumSilenceFrames && silenceSegments.size() < 128) silenceSegments.push_back({{"startFrame",silenceStart},{"frames",length},{"durationSeconds",double(length) / wav.sampleRate}});
	}
	Json::array_t peakValues, rmsValues, peakDbValues, rmsDbValues;
	double overallPeak = 0.0, overallSum = 0.0;
	for(uint32_t channel = 0; channel < wav.channels; ++channel)
	{
		const double rms = std::sqrt(sums[channel] / frames);
		peakValues.push_back(peaks[channel]);
		rmsValues.push_back(rms);
		peakDbValues.push_back(Dbfs(peaks[channel]));
		rmsDbValues.push_back(Dbfs(rms));
		overallPeak = std::max(overallPeak, peaks[channel]);
		overallSum += sums[channel];
	}
	const double overallRms = std::sqrt(overallSum / (frames * wav.channels));
	Json channelBalance = {{"rmsDbfs",rmsDbValues}};
	if(wav.channels >= 2) channelBalance["differenceDb"] = rmsDbValues[0].get<double>() - rmsDbValues[1].get<double>();
	Json::array_t spectrumBands;
	double dominantFrequency = 0.0;
	double dominantAmplitude = 0.0;
	double spectrumWeightedFrequency = 0.0;
	double spectrumWeight = 0.0;
	const std::vector<double> spectrumFrequencies = {31.5, 63.0, 125.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0, 12000.0, 16000.0};
	if(monoSamples.size() >= 32)
	{
		const double pi = 3.14159265358979323846;
		for(const double frequency : spectrumFrequencies)
		{
			if(frequency >= wav.sampleRate * 0.5) continue;
			const double phaseStep = 2.0 * pi * frequency / wav.sampleRate;
			const double cosineStep = std::cos(phaseStep);
			const double sineStep = std::sin(phaseStep);
			double cosine = 1.0, sine = 0.0, real = 0.0, imaginary = 0.0;
			for(const double sample : monoSamples)
			{
				real += sample * cosine;
				imaginary -= sample * sine;
				const double nextCosine = cosine * cosineStep - sine * sineStep;
				sine = sine * cosineStep + cosine * sineStep;
				cosine = nextCosine;
			}
			const double amplitude = 2.0 * std::sqrt(real * real + imaginary * imaginary) / monoSamples.size();
			spectrumBands.push_back({{"frequencyHz",frequency},{"amplitude",amplitude},{"dbfs",Dbfs(amplitude)}});
			if(amplitude > dominantAmplitude) { dominantAmplitude = amplitude; dominantFrequency = frequency; }
			spectrumWeightedFrequency += frequency * amplitude;
			spectrumWeight += amplitude;
		}
	}
	const double spectrumCentroid = spectrumWeight > 0.0 ? spectrumWeightedFrequency / spectrumWeight : 0.0;
	std::vector<double> monoPrefix(monoSquares.size() + 1, 0.0);
	for(size_t index = 0; index < monoSquares.size(); ++index) monoPrefix[index + 1] = monoPrefix[index] + monoSquares[index];
	auto windowStats = [&](uint64_t windowFrames)
	{
		windowFrames = std::max<uint64_t>(1, std::min<uint64_t>(windowFrames, frames));
		const uint64_t hop = std::max<uint64_t>(1, windowFrames / 4);
		double maximum = -120.0, total = 0.0;
		uint64_t count = 0;
		for(uint64_t start = 0; start + windowFrames <= frames; start += hop)
		{
			const double rms = std::sqrt((monoPrefix[start + windowFrames] - monoPrefix[start]) / windowFrames);
			const double dbfs = Dbfs(rms);
			maximum = std::max(maximum, dbfs);
			total += dbfs;
			++count;
		}
		if(!count)
		{
			maximum = Dbfs(std::sqrt(monoPrefix.back() / frames));
			total = maximum;
			count = 1;
		}
		return Json{{"windowSeconds",double(windowFrames) / wav.sampleRate},{"maxDbfs",maximum},{"meanDbfs",total / count},{"windows",count}};
	};
	const Json loudness = {{"method","rms_dbfs"},{"integratedDbfs",Dbfs(std::sqrt(monoPrefix.back() / frames))},{"peakDbfs",Dbfs(overallPeak)},
		{"momentary",windowStats(uint64_t(wav.sampleRate) * 2 / 5)},{"shortTerm",windowStats(uint64_t(wav.sampleRate) * 3)}};
	return {
		{"peak",{{"linear",overallPeak},{"dbfs",Dbfs(overallPeak)},{"perChannel",peakValues},{"perChannelDbfs",peakDbValues}}},
		{"rms",{{"linear",overallRms},{"dbfs",Dbfs(overallRms)},{"perChannel",rmsValues},{"perChannelDbfs",rmsDbValues}}},
		{"dynamicRangeDb",Dbfs(overallPeak) - Dbfs(overallRms)},
		{"clipping",{{"threshold",0.999},{"samples",clippedSamples},{"ratio",double(clippedSamples) / (frames * wav.channels)}}},
		{"silence",{{"threshold",1.0e-4},{"minimumDurationSeconds",0.1},{"frames",silentFrames},{"ratio",double(silentFrames) / frames},{"segments",silenceSegments}}},
		{"channelBalance",channelBalance},
		{"spectrum",{{"windowFrames",monoSamples.size()},{"dominantFrequencyHz",dominantFrequency},{"dominantAmplitude",dominantAmplitude},{"centroidHz",spectrumCentroid},{"bands",spectrumBands}}},
		{"loudness",loudness}
	};
}

struct ProcessHandle
{
	HANDLE process = nullptr;
	HANDLE thread = nullptr;
	~ProcessHandle() { if(thread) CloseHandle(thread); if(process) CloseHandle(process); }
};

// 各目标在自己的卷上暂存。失败回滚时保留无法恢复的备份。
struct RenderFiles
{
	const fs::path target, directory, wave, encoded, previous;
	bool saved = false;
	bool published = false;
	RenderFiles(const rop::ExportOptions &options, const std::string &jobId, size_t index)
		: target(options.output)
		, directory(target.parent_path() / (".rop-" + std::to_string(GetCurrentProcessId()) + "-" + jobId + "-" + std::to_string(index)))
		, wave(directory / "mix.wav"), encoded(directory / ("audio." + options.format)), previous(directory / "previous")
	{
		fs::create_directories(target.parent_path());
		if(!fs::create_directory(directory)) throw std::runtime_error("render staging directory already exists");
	}
	RenderFiles(const RenderFiles &) = delete;
	RenderFiles &operator=(const RenderFiles &) = delete;
	~RenderFiles()
	{
		std::error_code ignored;
		fs::remove(wave, ignored);
		fs::remove(encoded, ignored);
		fs::remove(directory, ignored);
	}
};

using Staging = std::vector<std::unique_ptr<RenderFiles>>;
std::mutex g_publishMutex;

void Publish(Staging &files, Json &warnings)
{
	if(files.size() == 1)
	{
		const auto &file = *files.front();
		if(!MoveFileExW(file.encoded.c_str(), file.target.c_str(), MOVEFILE_REPLACE_EXISTING))
			throw std::runtime_error("cannot publish render output, Windows error " + std::to_string(GetLastError()));
		return;
	}
	try
	{
		for(auto &file : files)
		{
			if(fs::exists(file->target))
			{
				if(!fs::is_regular_file(file->target) || !MoveFileW(file->target.c_str(), file->previous.c_str()))
					throw std::runtime_error("cannot back up " + file->target.u8string());
				file->saved = true;
			}
			if(!MoveFileW(file->encoded.c_str(), file->target.c_str()))
				throw std::runtime_error("cannot publish " + file->target.u8string());
			file->published = true;
		}
	} catch(const std::exception &error)
	{
		std::string message = error.what();
		for(auto it = files.rbegin(); it != files.rend(); ++it)
		{
			auto &file = **it;
			if(file.saved)
			{
				if(!MoveFileExW(file.previous.c_str(), file.target.c_str(), MOVEFILE_REPLACE_EXISTING))
					message += " | recover previous file from " + file.previous.u8string();
			} else if(file.published && !DeleteFileW(file.target.c_str()))
				message += " | cannot roll back " + file.target.u8string();
		}
		throw std::runtime_error(message);
	}
	for(const auto &file : files)
		if(file->saved && !DeleteFileW(file->previous.c_str()))
			warnings.push_back("旧文件仍保留在 " + file->previous.u8string());
}

Json ExportAudio(const rop::ExportOptions &options, const RenderFiles &file, const fs::path &root,
	const fs::path &mix, WavInfo &wav, const rop::CheckRender &check, bool single)
{
	check();
	const auto &format = options.format;
	Json item = AudioInfo(wav);
	item.update({{"output",file.target.u8string()},{"format",format},{"metadata",options.tags},{"warnings",Json::array()}});
	if(format == "flac")
	{
		uint64_t overRange = 0;
		const auto pcm = Quantize(wav, options.bits, overRange, check);
		if(single) std::vector<uint8_t>().swap(wav.data);
		rop::EncodeFlac(file.encoded, pcm, options.level, check, options.tags);
		rop::VerifyFlac(file.encoded, pcm, check);
		item["verification"] = {{"method","decoded_pcm"},{"passed",true},{"samplesCompared",pcm.samples.size()}};
		item["overRangeSamples"] = overRange;
		if(overRange) item["warnings"].push_back("浮点样本超出满量程，转换为整数时已限幅");
		item["bits"] = options.bits;
		item["compressionLevel"] = options.level;
		if(single)
		{
			item["analysis"] = AnalyzeAudio(wav, check, &pcm);
			item["analysisSource"] = "verified_pcm";
		}
	} else if(format == "wav")
	{
		if(single) fs::rename(mix, file.encoded);
		else fs::copy_file(mix, file.encoded);
		rop::WriteWaveTags(file.encoded, options.tags);
	} else
	{
		const rop::FloatAudio audio{wav.data.data() + wav.dataOffset, wav.dataBytes / (sizeof(float) * wav.channels), wav.sampleRate, wav.channels};
		rop::EncodeLossy(file.encoded, root, options, audio, check);
		item.erase("bits");
		item["codec"] = format == "ogg" ? "vorbis" : format;
		if(format == "ogg") item["quality"] = options.quality;
		else item["bitrateKbps"] = options.bitrate;
		if(format == "opus")
		{
			item["sampleRate"] = 48000;
			const uint64_t frames = (uint64_t(audio.frames) * 48000 + audio.rate - 1) / audio.rate;
			item["frames"] = frames;
			item["durationSeconds"] = double(frames) / 48000;
		}
	}
	item["bytes"] = fs::file_size(file.encoded);
	return item;
}

void Render(const Json &params, const fs::path &root, std::ofstream &log, const std::shared_ptr<JobState> &job)
{
	auto writeLog = [&](const Json &event) { WriteLog(log, event); };
	const std::string &jobId = job->jobId;
	if(!params.is_object()) throw std::runtime_error("params must be an object");
	if(!params.contains("input") || !params["input"].is_string()) throw std::invalid_argument("missing input");
	const auto inputName = params["input"].get<std::string>();
	if(inputName.empty() || inputName.find('\0') != std::string::npos) throw std::invalid_argument("invalid input");
	const fs::path input = fs::absolute(Utf16(inputName));
	if(!fs::is_regular_file(input)) throw std::runtime_error("input module does not exist");
	const fs::path renderer = params.value("renderer", Utf8((root / L"openmpt123.exe").wstring())).empty()
		? root / L"openmpt123.exe" : fs::absolute(Utf16(params.value("renderer", Utf8((root / L"openmpt123.exe").wstring()))));
	if(!fs::exists(renderer)) throw std::runtime_error("openmpt123.exe does not exist");
	const uint32_t samplerate = OptionInt(params, "samplerate", 48000, 8000, 192000);
	const uint32_t channels = OptionInt(params, "channels", 2, 1, 4);
	const int32_t subsong = OptionInt(params, "subsong", -1, -1, INT32_MAX);
	const uint32_t timeoutMs = OptionInt(params, "timeoutMs", 0, 0, INT32_MAX);
	if(channels == 3) throw std::invalid_argument("channels must be 1, 2 or 4");
	const auto outputs = ParseOutputs(params, input, samplerate, channels);
	const bool batch = params.contains("outputs");
	Staging files;
	for(size_t i = 0; i < outputs.size(); ++i) files.push_back(std::make_unique<RenderFiles>(outputs[i], jobId, i));
	const auto &mix = files.front()->wave;
	const std::wstring command = QuoteArg(renderer.wstring()) + L" --quiet --batch --no-progress --no-meters --float --samplerate " + std::to_wstring(samplerate)
		+ L" --channels " + std::to_wstring(channels) + L" --subsong " + std::to_wstring(subsong) + L" --force -o " + QuoteArg(mix.wstring()) + L" -- " + QuoteArg(input.wstring());
	const std::string format = batch ? "batch" : outputs.front().format;
	Json start = {{"event","start"},{"jobId",jobId},{"input",input.u8string()},{"format",format}};
	if(batch)
		for(const auto &output : outputs) start["outputs"].push_back(output.output.u8string());
	else start["output"] = outputs.front().output.u8string();
	writeLog(start);
	STARTUPINFOW startup{sizeof(startup)};
	PROCESS_INFORMATION info{};
	std::wstring mutableCommand = command;
	if(!CreateProcessW(nullptr, mutableCommand.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, renderer.parent_path().c_str(), &startup, &info))
		throw std::runtime_error("unable to start openmpt123");
	ProcessHandle process{info.hProcess, info.hThread};
	{
		std::lock_guard lock(job->mutex);
		job->process = process.process;
		if(job->cancelRequested) TerminateProcess(process.process, 125);
	}
	const auto started = std::chrono::steady_clock::now();
	const auto expired = [&] { return timeoutMs && std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(timeoutMs); };
	const auto checkLocked = [&]
	{
		if(job->cancelRequested) throw std::runtime_error("render cancelled");
		if(expired()) throw std::runtime_error("render timed out");
	};
	const rop::CheckRender check = [&]
	{
		std::lock_guard lock(job->mutex);
		checkLocked();
	};
	for(;;)
	{
		const DWORD wait = WaitForSingleObject(process.process, 50);
		if(wait == WAIT_OBJECT_0) break;
		std::lock_guard lock(job->mutex);
		if(job->cancelRequested || expired() || wait == WAIT_FAILED)
		{
			TerminateProcess(process.process, job->cancelRequested ? 125 : 124);
			WaitForSingleObject(process.process, INFINITE);
			job->process = nullptr;
			checkLocked();
			throw std::runtime_error("renderer wait failed");
		}
	}
	{
		std::lock_guard lock(job->mutex);
		job->process = nullptr;
		checkLocked();
	}
	DWORD exitCode = 0;
	GetExitCodeProcess(process.process, &exitCode);
	if(exitCode != 0) throw std::runtime_error("openmpt123 failed with exit code " + std::to_string(exitCode));
	auto wav = LoadWav(mix);
	if(wav.sampleRate != samplerate || wav.channels != channels) throw std::runtime_error("unexpected renderer audio format");
	if(wav.format != 3 || wav.bits != 32 || wav.dataBytes % (sizeof(float) * wav.channels) != 0)
		throw std::runtime_error("expected complete float32 WAV frames");
	Json result, event = {{"event","complete"},{"jobId",jobId},{"format",format}};
	if(batch)
	{
		result = {{"format","batch"},{"outputs",Json::array()},{"warnings",Json::array()},{"bytes",0}};
		event["outputs"] = Json::array();
		uint64_t totalBytes = 0;
		for(size_t i = 0; i < outputs.size(); ++i)
		{
			auto item = ExportAudio(outputs[i], *files[i], root, mix, wav, check, false);
			totalBytes += item.at("bytes").get<uint64_t>();
			Json record = {{"output",item["output"]},{"format",item["format"]},{"bytes",item["bytes"]}};
			if(item.contains("verification")) record["verification"] = item["verification"];
			event["outputs"].push_back(std::move(record));
			for(const auto &warning : item["warnings"])
				result["warnings"].push_back({{"output",item["output"]},{"message",warning}});
			result["outputs"].push_back(std::move(item));
			std::lock_guard lock(job->mutex);
			job->progress = double(i + 1) / (outputs.size() + 1);
		}
		result["bytes"] = totalBytes;
	} else
	{
		result = ExportAudio(outputs.front(), *files.front(), root, mix, wav, check, true);
		for(const auto *field : {"bits","compressionLevel","verification","overRangeSamples","quality","bitrateKbps"})
			if(result.contains(field)) event[field] = result[field];
	}
	if(!result.contains("analysis"))
	{
		result["analysisSource"] = "float_mix";
		result["mixSampleRate"] = wav.sampleRate;
		result["mixFrames"] = wav.dataBytes / (sizeof(float) * wav.channels);
		result["analysis"] = AnalyzeAudio(wav, check);
	}
	result.update({{"jobId",jobId},{"status","completed"},{"renderer",renderer.u8string()}});
	event["bytes"] = result["bytes"];
	// 发布期间串行替换，避免同一进程内多个批次交叉回滚。
	std::lock_guard publishLock(g_publishMutex);
	std::lock_guard lock(job->mutex);
	checkLocked();
	Publish(files, result["warnings"]);
	writeLog(event);
	job->output = std::move(result);
	job->status = "completed";
	job->progress = 1.0;
	job->updatedAt = NowUtc();
}
}

int wmain(int argc, wchar_t **argv)
{
	try
	{
		const fs::path executable = fs::absolute(argv[0]).parent_path();
		const fs::path logPath = argc > 1 ? fs::absolute(argv[1]) : executable / L"rop-render.jsonl";
		fs::create_directories(logPath.parent_path());
		g_logPath = logPath;
		std::ofstream log(logPath, std::ios::app);
		if(!log) throw std::runtime_error("unable to open render log");
		std::string line;
		while(std::getline(std::cin, line))
		{
			if(line.empty()) continue;
			Json response;
			const Json request = Json::parse(line, nullptr, false);
			if(request.is_discarded()) response = {{"jsonrpc","2.0"},{"id",nullptr},{"error",{{"code",-32700},{"message","Parse error"}}}};
			else
			{
				const Json id = request.contains("id") ? request["id"] : Json(nullptr);
				try
				{
					if(request.value("jsonrpc", "") != "2.0") throw std::runtime_error("jsonrpc must be 2.0");
					const std::string method = request.value("method", "");
					if(method == "render" || method == "render.stems")
					{
						const auto job = NewJob();
						const Json params = request.value("params", Json::object());
						const Json queued = JobSnapshot(job);
						response = {{"jsonrpc","2.0"},{"id",id},{"result",queued}};
						g_workers.emplace_back([job, params, executable, method, &log]()
						{
							try
							{
								{
									std::lock_guard lock(job->mutex);
									if(job->cancelRequested)
									{
										const Json errorData = {{"code",-32002},{"message","render cancelled"},{"data",{{"jobId",job->jobId}}}};
										job->status = "cancelled";
										job->progress = 1.0;
										job->error = errorData;
										job->updatedAt = NowUtc();
										WriteLog(log, {{"event","cancelled"},{"jobId",job->jobId}});
										return;
									}
								}
								SetJob(job, "running", 0.0);
								if(method == "render")
								{
									Render(params, executable, log, job);
								} else
								{
									const auto check = [&]
									{
										std::lock_guard lock(job->mutex);
										if(job->cancelRequested) throw std::runtime_error("render cancelled");
									};
									const auto progress = [&](double value)
									{
										std::lock_guard lock(job->mutex);
										job->progress = value;
									};
									Json result = rop::RenderStems(params, check, progress, [&](const Json &event) { WriteLog(log, event); });
									result["jobId"] = job->jobId;
									SetJob(job, "completed", 1.0, result);
								}
							} catch(const std::exception &error)
							{
								const std::string message = error.what();
								const bool cancelled = message == "render cancelled";
								const bool timedOut = message == "render timed out";
								const std::string status = cancelled ? "cancelled" : (timedOut ? "timed_out" : "failed");
								const int code = cancelled ? -32002 : -32001;
								const Json errorData = {{"code",code},{"message",message},{"data",{{"jobId",job->jobId}}}};
								WriteLog(log, {{"event",timedOut ? "timeout" : status},{"jobId",job->jobId},{"message",message}});
								SetJob(job, status, 1.0, Json(nullptr), errorData);
							}
						});
					} else if(method == "render.status")
					{
						response = {{"jsonrpc","2.0"},{"id",id},{"result",GetJob(request.value("params", Json::object()))}};
					} else if(method == "render.cancel")
					{
						response = {{"jsonrpc","2.0"},{"id",id},{"result",CancelJob(request.value("params", Json::object()))}};
					} else if(method == "render.logs")
					{
						response = {{"jsonrpc","2.0"},{"id",id},{"result",ReadLogs(request.value("params", Json::object()))}};
					} else if(method == "render.review")
					{
						response = {{"jsonrpc","2.0"},{"id",id},{"result",ReviewJob(request.value("params", Json::object()))}};
					} else throw std::runtime_error("method must be render, render.stems, render.status, render.cancel, render.logs or render.review");
				} catch(const std::invalid_argument &error) { response = {{"jsonrpc","2.0"},{"id",id},{"error",{{"code",-32602},{"message",error.what()}}}}; }
				catch(const std::out_of_range &error) { response = {{"jsonrpc","2.0"},{"id",id},{"error",{{"code",-32004},{"message",error.what()}}}}; }
				catch(const std::exception &error) { response = {{"jsonrpc","2.0"},{"id",id},{"error",{{"code",-32001},{"message",error.what()}}}}; }
			}
			std::cout << response.dump() << '\n' << std::flush;
		}
		for(auto &worker : g_workers) if(worker.joinable()) worker.join();
		return 0;
	} catch(const std::exception &error) { std::cerr << error.what() << '\n'; return 2; }
}
