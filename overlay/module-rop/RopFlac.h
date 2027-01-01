#pragma once

#include <cstdint>
#include <filesystem>
#include "RopAudio.h"
#include <vector>

namespace rop
{
// 交错的有符号整数样本，按实际位深右对齐。编码和回读共用这一份基准。
struct IntegerPcm
{
	uint32_t sampleRate;
	uint32_t channels;
	uint32_t bits;
	std::vector<int32_t> samples;
};

void EncodeFlac(const std::filesystem::path &path, const IntegerPcm &pcm, unsigned level, const CheckRender &check, const Tags &tags = {});
void VerifyFlac(const std::filesystem::path &path, const IntegerPcm &pcm, const CheckRender &check);
}
