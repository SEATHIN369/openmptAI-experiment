#pragma once

#include <windows.h>
#include <stdexcept>
#include <string>

namespace rop::pipe
{
inline constexpr DWORD replyLimit = 1024 * 1024;

// 一个 WriteFile 对应一条消息。所有续读共用一个截止时间。
inline std::string Transfer(HANDLE pipe, HANDLE event, const std::string &payload)
{
	if(!event)
		throw std::runtime_error("无法创建管道事件");
	const auto deadline = GetTickCount64() + 3000;
	std::string reply;
	char buffer[16384];
	bool sending = true;
	for(;;)
	{
		const auto now = GetTickCount64();
		if(now >= deadline)
			throw std::runtime_error("ROP 响应超时");
		OVERLAPPED op{};
		op.hEvent = event;
		DWORD bytes = 0;
		const BOOL ok = sending
			? WriteFile(pipe, payload.data(), static_cast<DWORD>(payload.size()), &bytes, &op)
			: ReadFile(pipe, buffer, sizeof(buffer), &bytes, &op);
		DWORD error = ok ? ERROR_SUCCESS : GetLastError();
		if(error == ERROR_IO_PENDING)
		{
			if(WaitForSingleObject(event, static_cast<DWORD>(deadline - now)) != WAIT_OBJECT_0)
			{
				CancelIoEx(pipe, &op);
				// 等待取消完成，确保内核不再使用栈上的缓冲区和 OVERLAPPED。
				GetOverlappedResult(pipe, &op, &bytes, TRUE);
				throw std::runtime_error("ROP 响应超时");
			}
		}
		if(error == ERROR_IO_PENDING || error == ERROR_MORE_DATA)
			error = GetOverlappedResult(pipe, &op, &bytes, FALSE) ? ERROR_SUCCESS : GetLastError();
		if(!bytes || (error && (sending || error != ERROR_MORE_DATA)) || (sending && bytes != payload.size()))
			throw std::runtime_error("ROP 通信中断或报文不完整");
		if(sending)
		{
			sending = false;
			continue;
		}
		if(bytes > replyLimit - reply.size() || (error == ERROR_MORE_DATA && bytes == replyLimit - reply.size()))
			throw std::runtime_error("ROP 回复超过 1 MiB");
		reply.append(buffer, bytes);
		if(!error)
			return reply;
	}
}
}
