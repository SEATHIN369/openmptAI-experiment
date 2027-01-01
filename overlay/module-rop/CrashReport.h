#pragma once
#include <windows.h>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <nlohmann/json.hpp>

namespace crash
{
namespace fs = std::filesystem;
using Json = nlohmann::json;

// 只从监测器已有的两份日志中选取异常退出记录，时间戳使用十进制字符串，避免 JSON 数值损失精度。
inline Json FindExit(const fs::path &folder, DWORD pid, const std::string &created)
{
	Json match;
	for(const auto *file : {L"exit-log.jsonl.1", L"exit-log.jsonl"})
	{
		std::ifstream log(folder / file, std::ios::binary);
		std::string line;
		while(std::getline(log, line))
		{
			if(line.size() > 1024)
				continue;
			auto row = Json::parse(line, nullptr, false);
			if(!row.is_object() || row["event"] != "abnormal_exit" || !row["pid"].is_number_unsigned()
				|| !row["created"].is_string() || !row["exitCode"].is_number_unsigned()
				|| !row["time"].is_string() || (pid && row["pid"] != pid) || (!created.empty() && row["created"] != created))
				continue;
			const auto &stamp = row["created"].get_ref<const std::string &>();
			if(stamp.empty() || stamp.size() > 19 || stamp.find_first_not_of("0123456789") != std::string::npos)
				continue;
			match = std::move(row);
		}
	}
	return match;
}

inline fs::path ReportPath(const fs::path &folder, const Json &record)
{
	return folder / L"reports" / (std::to_string(record.at("pid").get<DWORD>()) + "-" + record.at("created").get<std::string>() + ".json");
}

Json Analyze(const fs::path &run, const fs::path &symbols, const Json &record);
bool Publish(const fs::path &folder, const Json &report);
}
