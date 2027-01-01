#include "stdafx.h"
#include "AiSessionDialog.h"

#include "Localization.h"
#include "Mainfrm.h"
#include "resource.h"

#include <filesystem>
#include <stdexcept>

OPENMPT_NAMESPACE_BEGIN

BEGIN_MESSAGE_MAP(AiSessionDlg, ResizableDialog)
	ON_COMMAND(IDC_AI_CONNECT, &AiSessionDlg::OnConnect)
	ON_COMMAND(IDC_AI_REFRESH, &AiSessionDlg::OnRefresh)
	ON_COMMAND(IDC_AI_STOP, &AiSessionDlg::OnStop)
	ON_MESSAGE(WM_APP + 0x61, &AiSessionDlg::OnContextReady)
	ON_WM_DESTROY()
END_MESSAGE_MAP()

AiSessionDlg::AiSessionDlg(CWnd *parent)
	: ResizableDialog(IDD_AI_SESSION, parent)
{
	// MFC 无法稳定地按资源 ID 查找魔改版的隔离语言模块，临时使用宿主内置模板。
	const auto previousResourceModule = AfxGetResourceHandle();
	AfxSetResourceHandle(GetModuleHandle(nullptr));
	const BOOL created = Create(IDD_AI_SESSION, parent);
	AfxSetResourceHandle(previousResourceModule);
	if(!created)
		m_createError = GetLastError();
}

AiSessionDlg::~AiSessionDlg()
{
	CloseProxy();
}

void AiSessionDlg::DoDataExchange(CDataExchange *exchange)
{
	ResizableDialog::DoDataExchange(exchange);
	DDX_Control(exchange, IDC_AI_STATUS, m_status);
	DDX_Control(exchange, IDC_AI_CONTEXT, m_context);
}

BOOL AiSessionDlg::OnInitDialog()
{
	// 当前资源模板由隔离语言模块直接加载，跳过依赖资源名重新查找的动态布局初始化。
	DialogBase::OnInitDialog();
	SetStatus(Tr(_T("未连接。当前为只读 AI 会话演示。")));
	return TRUE;
}

void AiSessionDlg::OnDPIChanged()
{
}

void AiSessionDlg::SetStatus(const CString &status)
{
	if(m_status.GetSafeHwnd())
		m_status.SetWindowText(status);
}

bool AiSessionDlg::StartProxy()
{
	if(m_process)
		return true;
	wchar_t modulePath[MAX_PATH]{};
	const auto length = GetModuleFileNameW(nullptr, modulePath, static_cast<DWORD>(std::size(modulePath)));
	if(!length || length >= std::size(modulePath))
		return false;
	const auto proxyPath = std::filesystem::path(modulePath).parent_path().parent_path() / L"RopSession.exe";
	if(!std::filesystem::exists(proxyPath))
		return false;
	SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
	HANDLE childStdoutRead = nullptr, childStdoutWrite = nullptr;
	HANDLE childStdinRead = nullptr, childStdinWrite = nullptr;
	if(!CreatePipe(&childStdoutRead, &childStdoutWrite, &attributes, 0) ||
		!CreatePipe(&childStdinRead, &childStdinWrite, &attributes, 0))
	{
		if(childStdoutRead) CloseHandle(childStdoutRead);
		if(childStdoutWrite) CloseHandle(childStdoutWrite);
		if(childStdinRead) CloseHandle(childStdinRead);
		if(childStdinWrite) CloseHandle(childStdinWrite);
		return false;
	}
	SetHandleInformation(childStdoutRead, HANDLE_FLAG_INHERIT, 0);
	SetHandleInformation(childStdinWrite, HANDLE_FLAG_INHERIT, 0);
	STARTUPINFOW startup{sizeof(startup)};
	startup.dwFlags = STARTF_USESTDHANDLES;
	startup.hStdInput = childStdinRead;
	startup.hStdOutput = childStdoutWrite;
	startup.hStdError = childStdoutWrite;
	PROCESS_INFORMATION processInfo{};
	std::wstring command = L"\"" + proxyPath.wstring() + L"\"";
	const BOOL created = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
		nullptr, proxyPath.parent_path().wstring().c_str(), &startup, &processInfo);
	CloseHandle(childStdoutWrite);
	CloseHandle(childStdinRead);
	if(!created)
	{
		CloseHandle(childStdoutRead);
		CloseHandle(childStdinWrite);
		return false;
	}
	m_process = processInfo.hProcess;
	m_thread = processInfo.hThread;
	m_stdout = childStdoutRead;
	m_stdin = childStdinWrite;
	return true;
}

void AiSessionDlg::CloseProxy()
{
	if(m_worker.joinable())
	{
		if(m_process && WaitForSingleObject(m_process, 0) == WAIT_TIMEOUT)
			TerminateProcess(m_process, 0);
		m_worker.join();
	}
	if(m_stdin)
	{
		CloseHandle(m_stdin);
		m_stdin = nullptr;
	}
	if(m_stdout)
	{
		CloseHandle(m_stdout);
		m_stdout = nullptr;
	}
	if(m_process)
	{
		if(WaitForSingleObject(m_process, 0) == WAIT_TIMEOUT)
			TerminateProcess(m_process, 0);
		CloseHandle(m_process);
		m_process = nullptr;
	}
	if(m_thread)
	{
		CloseHandle(m_thread);
		m_thread = nullptr;
	}
	m_sessionId.clear();
}

std::string AiSessionDlg::ReadLine()
{
	std::string line;
	const auto deadline = GetTickCount64() + 5000;
	while(GetTickCount64() < deadline)
	{
		DWORD available = 0;
		if(!PeekNamedPipe(m_stdout, nullptr, 0, nullptr, &available, nullptr))
			throw std::runtime_error("AI 会话代理输出管道已断开");
		if(available)
		{
			std::string chunk(available, '\0');
			DWORD bytes = 0;
			if(!ReadFile(m_stdout, chunk.data(), available, &bytes, nullptr) || !bytes)
				throw std::runtime_error("AI 会话代理读取失败");
			line.append(chunk.data(), bytes);
			if(const auto end = line.find('\n'); end != std::string::npos)
				return line.substr(0, end);
		}
		if(WaitForSingleObject(m_process, 0) == WAIT_OBJECT_0)
			throw std::runtime_error("AI 会话代理已退出");
		Sleep(10);
	}
	throw std::runtime_error("AI 会话代理响应超时");
}

AiSessionDlg::Json AiSessionDlg::Send(const std::string &method, const Json &params)
{
	if(!m_stdin || !m_stdout)
		throw std::runtime_error("AI 会话代理未启动");
	Json request{{"protocol", "1G-6.1"}, {"requestId", ++m_requestId}, {"method", method}};
	request.update(params);
	const auto payload = request.dump() + '\n';
	if(payload.size() > 65536)
		throw std::runtime_error("AI 会话请求过大");
	DWORD written = 0;
	if(!WriteFile(m_stdin, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr) || written != payload.size())
		throw std::runtime_error("AI 会话代理写入失败");
	const auto response = Json::parse(ReadLine(), nullptr, false);
	if(!response.is_object() || response.value("requestId", 0ULL) != m_requestId)
		throw std::runtime_error("AI 会话响应编号不匹配");
	return response;
}

void AiSessionDlg::ShowContext(const Json &reply)
{
	if(!reply.value("ok", false))
		throw std::runtime_error(reply.value("error", Json::object()).value("message", "AI 会话失败"));
	const auto &context = reply.at("context");
	m_context.SetWindowText(mpt::ToCString(mpt::ToUnicode(mpt::Charset::UTF8, context.dump(2))));
}

void AiSessionDlg::OnConnect()
{
	try
	{
		if(!StartProxy())
			throw std::runtime_error("找不到 RopSession.exe");
		const auto started = Send("session.start", {{"targetPid", GetCurrentProcessId()}, {"client", "OpenMPT AI Panel"}});
		if(!started.value("ok", false))
			throw std::runtime_error(started.value("error", Json::object()).value("message", "会话启动失败"));
		m_sessionId = started.at("sessionId").get<std::string>();
		SetStatus(Tr(_T("会话已连接，正在读取只读上下文……")));
		StartContextRead();
	} catch(const std::exception &error)
	{
		SetStatus(mpt::ToCString(mpt::ToUnicode(mpt::Charset::UTF8, error.what())));
		CloseProxy();
	}
}

void AiSessionDlg::OnRefresh()
{
	if(m_sessionId.empty())
	{
		SetStatus(Tr(_T("请先连接 AI 会话。")));
		return;
	}
	SetStatus(Tr(_T("正在刷新只读上下文……")));
	StartContextRead();
}

void AiSessionDlg::StartContextRead()
{
	if(m_worker.joinable())
		m_worker.join();
	const auto sessionId = m_sessionId;
	m_worker = std::thread([this, sessionId]() {
		Json reply;
		std::string error;
		try
		{
			reply = Send("context.read", {{"sessionId", sessionId}});
		} catch(const std::exception &exception)
		{
			error = exception.what();
		}
		{
			std::lock_guard<std::mutex> lock(m_workerMutex);
			m_workerReply = std::move(reply);
			m_workerError = std::move(error);
		}
		if(m_hWnd)
			PostMessage(WM_APP + 0x61);
	});
}

LRESULT AiSessionDlg::OnContextReady(WPARAM, LPARAM)
{
	Json reply;
	std::string error;
	{
		std::lock_guard<std::mutex> lock(m_workerMutex);
		reply = std::move(m_workerReply);
		error = std::move(m_workerError);
	}
	if(m_worker.joinable())
		m_worker.join();
	if(!error.empty())
	{
		SetStatus(mpt::ToCString(mpt::ToUnicode(mpt::Charset::UTF8, error)));
		return 0;
	}
	try
	{
		ShowContext(reply);
		SetStatus(Tr(_T("只读上下文已更新。")));
	} catch(const std::exception &exception)
	{
		SetStatus(mpt::ToCString(mpt::ToUnicode(mpt::Charset::UTF8, exception.what())));
	}
	return 0;
}

void AiSessionDlg::OnStop()
{
	try
	{
		if(!m_sessionId.empty())
			Send("session.stop", {{"sessionId", m_sessionId}});
		SetStatus(Tr(_T("会话已停止。")));
	} catch(const std::exception &error)
	{
		SetStatus(mpt::ToCString(mpt::ToUnicode(mpt::Charset::UTF8, error.what())));
	}
	CloseProxy();
}

void AiSessionDlg::OnCancel()
{
	OnStop();
	DestroyWindow();
}

void AiSessionDlg::OnDestroy()
{
	CloseProxy();
	ResizableDialog::OnDestroy();
}

OPENMPT_NAMESPACE_END
