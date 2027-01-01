#include <windows.h>
#include <objbase.h>
#include <nlohmann/json.hpp>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "AiSessionProtocol.h"

#pragma comment(lib, "ole32.lib")

using Json = nlohmann::json;

namespace
{

struct Handle
{
	HANDLE value = nullptr;
	~Handle() { if(value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
	Handle(const Handle &) = delete;
	Handle &operator=(const Handle &) = delete;
	explicit Handle(HANDLE handle) : value(handle) { }
};

struct Session
{
	std::string id;
	DWORD targetPid = 0;
	uint64_t nextRequest = 0;
	uint64_t lastHeartbeat = 0;
	Handle process{nullptr};
	bool active = false;
};

uint64_t NowMs()
{
	return GetTickCount64();
}

DWORD ParsePid(const Json &value)
{
	if(!value.is_number_unsigned() || value.get<uint64_t>() == 0 || value.get<uint64_t>() > MAXDWORD)
		throw std::runtime_error("targetPid must be a positive process ID");
	return value.get<DWORD>();
}

bool IsRunning(const Session &session, DWORD *exitCode = nullptr)
{
	if(!session.process.value)
		return false;
	const auto state = WaitForSingleObject(session.process.value, 0);
	if(state == WAIT_TIMEOUT)
		return true;
	DWORD code = 0;
	if(!GetExitCodeProcess(session.process.value, &code))
		return false;
	if(exitCode)
		*exitCode = code;
	return false;
}

void Transfer(HANDLE pipe, bool write, void *data, DWORD length)
{
	Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
	if(!event.value)
		throw std::runtime_error("unable to create pipe event");
	OVERLAPPED operation{};
	operation.hEvent = event.value;
	DWORD bytes = 0;
	BOOL ok = write ? WriteFile(pipe, data, length, &bytes, &operation) : ReadFile(pipe, data, length, &bytes, &operation);
	if(!ok && GetLastError() == ERROR_IO_PENDING)
	{
		if(WaitForSingleObject(event.value, 3000) != WAIT_OBJECT_0)
		{
			CancelIoEx(pipe, &operation);
			GetOverlappedResult(pipe, &operation, &bytes, TRUE);
			throw std::runtime_error("ROP request timed out");
		}
		ok = GetOverlappedResult(pipe, &operation, &bytes, FALSE);
	}
	if(!ok || !bytes || (write && bytes != length))
		throw std::runtime_error("ROP pipe transfer failed");
}

Json CallRop(Session &session, const std::string &method, const Json &params)
{
	if(!IsRunning(session))
		throw std::runtime_error("OpenMPT process has exited");
	const auto id = ++session.nextRequest;
	const auto payload = Json{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}}.dump();
	if(payload.size() > 4096)
		throw std::runtime_error("ROP request exceeds 4096 bytes");
	const auto pipeName = L"\\\\.\\pipe\\OpenMPT.ROP." + std::to_wstring(session.targetPid);
	const auto deadline = NowMs() + 3000;
	HANDLE raw = INVALID_HANDLE_VALUE;
	for(;;)
	{
		raw = CreateFileW(pipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
			FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
		if(raw != INVALID_HANDLE_VALUE)
			break;
		if(GetLastError() != ERROR_PIPE_BUSY || NowMs() >= deadline)
			throw std::runtime_error("OpenMPT ROP pipe is unavailable");
		WaitNamedPipeW(pipeName.c_str(), 150);
	}
	Handle pipe(raw);
	DWORD mode = PIPE_READMODE_MESSAGE;
	ULONG serverPid = 0;
	if(!GetNamedPipeServerProcessId(raw, &serverPid) || serverPid != session.targetPid ||
		!SetNamedPipeHandleState(raw, &mode, nullptr, nullptr))
		throw std::runtime_error("ROP pipe identity check failed");
	Transfer(raw, true, const_cast<char *>(payload.data()), static_cast<DWORD>(payload.size()));
	std::vector<char> buffer(65536);
	DWORD bytes = 0;
	// Transfer uses a fixed output length, while the message pipe returns its actual size.
	Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
	if(!event.value)
		throw std::runtime_error("unable to create response event");
	OVERLAPPED operation{};
	operation.hEvent = event.value;
	BOOL ok = ReadFile(raw, buffer.data(), static_cast<DWORD>(buffer.size()), &bytes, &operation);
	if(!ok && GetLastError() == ERROR_IO_PENDING)
	{
		if(WaitForSingleObject(event.value, 3000) != WAIT_OBJECT_0)
		{
			CancelIoEx(raw, &operation);
			throw std::runtime_error("ROP response timed out");
		}
		ok = GetOverlappedResult(raw, &operation, &bytes, FALSE);
	}
	if(!ok || !bytes)
		throw std::runtime_error("ROP response transfer failed");
	const auto response = Json::parse(buffer.data(), buffer.data() + bytes, nullptr, false);
	if(!response.is_object() || response.value("jsonrpc", "") != "2.0" || response.value("id", 0ULL) != id)
		throw std::runtime_error("invalid ROP response");
	return response;
}

std::string NewSessionId()
{
	GUID guid{};
	if(FAILED(CoCreateGuid(&guid)))
		throw std::runtime_error("unable to create session ID");
	const auto *bytes = reinterpret_cast<const unsigned char *>(&guid);
	static constexpr char hex[] = "0123456789abcdef";
	std::string id;
	for(size_t i = 0; i < sizeof(guid); ++i)
	{
		id += hex[bytes[i] >> 4];
		id += hex[bytes[i] & 15];
	}
	return id;
}

Json Error(const Json &request, int code, const char *message)
{
	return {{"protocol", rop::session::protocolVersion}, {"requestId", request.value("requestId", 0ULL)},
		{"ok", false}, {"error", {{"code", code}, {"message", message}}}};
}

Json RequireSession(const Json &request, Session &session)
{
	if(!session.active)
		return Error(request, -32001, "session is not active");
	if(request.value("sessionId", "") != session.id)
		return Error(request, -32003, "session identity mismatch");
	if(!IsRunning(session))
		return Error(request, -32004, "OpenMPT process has exited");
	session.lastHeartbeat = NowMs();
	return {};
}

Json Start(const Json &request, Session &session)
{
	if(session.active)
		return Error(request, -32002, "session already active");
	if(!request.contains("targetPid"))
		return Error(request, -32602, "targetPid is required");
	const auto pid = ParsePid(request["targetPid"]);
	Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid));
	if(!process.value || WaitForSingleObject(process.value, 0) != WAIT_TIMEOUT)
		return Error(request, -32004, "target process is not running");
	session.id = NewSessionId();
	session.targetPid = pid;
	session.nextRequest = 0;
	session.lastHeartbeat = NowMs();
	session.process.value = process.value;
	process.value = nullptr;
	session.active = true;
	return {{"protocol", rop::session::protocolVersion}, {"requestId", request.value("requestId", 0ULL)}, {"ok", true},
		{"sessionId", session.id}, {"targetPid", session.targetPid}, {"state", "active"}, {"readOnly", true},
		{"heartbeatTimeoutMs", rop::session::heartbeatTimeoutMs}};
}

Json Context(const Json &request, Session &session)
{
	if(const auto failure = RequireSession(request, session); !failure.is_null())
		return failure;
	const auto hello = CallRop(session, "rop.hello", Json::object());
	const auto editor = CallRop(session, "editor.get", Json::object());
	if(hello.contains("error"))
		return Error(request, -32005, "ROP hello failed");
	if(editor.contains("error"))
		return Error(request, -32005, "editor context failed");
	Json context = {{"sessionId", session.id}, {"targetPid", session.targetPid}, {"requestId", request.value("requestId", 0ULL)},
		{"documentId", editor["result"].value("active", Json::object()).value("documentId", 0ULL)},
		{"revision", editor["result"].value("active", Json::object()).value("revision", 0ULL)},
		{"hello", hello.value("result", Json::object())}, {"editor", editor.value("result", Json::object())},
		{"views", Json::object()}};
	const auto readView = [&](const char *name, const Json &params) {
		const auto response = CallRop(session, "project.inspect", params);
		context["views"][name] = response.value("result", response.value("error", Json::object()));
	};
	readView("overview", {{"view", "overview"}});
	readView("message", {{"view", "message"}});
	const auto orders = CallRop(session, "order.read", Json::object());
	context["views"]["orders"] = orders.value("result", orders.value("error", Json::object()));
	return {{"protocol", rop::session::protocolVersion}, {"requestId", request.value("requestId", 0ULL)},
		{"ok", true}, {"context", std::move(context)}};
}

Json HandleRequest(const Json &request, Session &session)
{
	if(!request.is_object() || request.value("protocol", "") != rop::session::protocolVersion ||
		!request.contains("requestId") || !request["requestId"].is_number_unsigned() || !request.contains("method"))
		return Error(request, -32600, "invalid session request");
	const auto method = request["method"].get<std::string>();
	if(method == "session.start")
		return Start(request, session);
	if(method == "session.heartbeat")
	{
		if(const auto failure = RequireSession(request, session); !failure.is_null())
			return failure;
		return {{"protocol", rop::session::protocolVersion}, {"requestId", request["requestId"]}, {"ok", true},
			{"sessionId", session.id}, {"targetPid", session.targetPid}, {"state", "active"}, {"lastHeartbeatMs", session.lastHeartbeat}};
	}
	if(method == "context.read")
		return Context(request, session);
	if(method == "session.status")
	{
		return {{"protocol", rop::session::protocolVersion}, {"requestId", request["requestId"]}, {"ok", true},
			{"sessionId", session.id}, {"targetPid", session.targetPid}, {"state", session.active && IsRunning(session) ? "active" : "stopped"}};
	}
	if(method == "session.stop")
	{
		if(const auto failure = RequireSession(request, session); !failure.is_null())
			return failure;
		const auto id = session.id;
		session.active = false;
		if(session.process.value)
		{
			CloseHandle(session.process.value);
			session.process.value = nullptr;
		}
		return {{"protocol", rop::session::protocolVersion}, {"requestId", request["requestId"]}, {"ok", true},
			{"sessionId", id}, {"state", "stopped"}};
	}
	return Error(request, -32601, "unknown session method");
}

} // namespace

int wmain()
{
	Session session;
	std::string line;
	while(std::getline(std::cin, line))
	{
		if(line.empty())
			continue;
		const auto request = Json::parse(line, nullptr, false);
		Json response;
		try
		{
			response = request.is_discarded() ? Error(Json::object(), -32700, "invalid JSON") : HandleRequest(request, session);
		} catch(const std::exception &error)
		{
			response = Error(request.is_object() ? request : Json::object(), -32000, error.what());
		}
		std::cout << response.dump() << '\n' << std::flush;
	}
	return 0;
}
