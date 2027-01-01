#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>

namespace rop
{
using CheckRender = std::function<void()>;
using Tags = std::map<std::string, std::string>;

struct ExportOptions
{
	std::filesystem::path output;
	std::string format;
	Tags tags;
	uint32_t bits = 24;
	uint32_t level = 5;
	int bitrate = 0;
	int quality = 6;
};

// 来源是 openmpt123 的交错浮点 WAV，按块复制以避免未对齐访问。
struct FloatAudio
{
	const uint8_t *data;
	std::size_t frames;
	uint32_t rate;
	uint32_t channels;
};

void WriteWaveTags(const std::filesystem::path &path, const Tags &tags);
void EncodeLossy(const std::filesystem::path &path, const std::filesystem::path &root, const ExportOptions &options,
	const FloatAudio &audio, const CheckRender &check);
}
