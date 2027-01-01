#pragma once

#include "ResizableDialog.h"
#include <nlohmann/json.hpp>
#include <mutex>
#include <thread>

OPENMPT_NAMESPACE_BEGIN

class AiSessionDlg : public ResizableDialog
{
public:
	explicit AiSessionDlg(CWnd *parent);
	~AiSessionDlg() override;
	DWORD GetCreateError() const { return m_createError; }

protected:
	void DoDataExchange(CDataExchange *exchange) override;
	BOOL OnInitDialog() override;
	void OnCancel() override;
	void OnDPIChanged() override;

	afx_msg void OnConnect();
	afx_msg void OnRefresh();
	afx_msg void OnStop();
	afx_msg void OnDestroy();
	afx_msg LRESULT OnContextReady(WPARAM, LPARAM);
	DECLARE_MESSAGE_MAP()

private:
	using Json = nlohmann::json;

	bool StartProxy();
	void CloseProxy();
	Json Send(const std::string &method, const Json &params = Json::object());
	std::string ReadLine();
	void SetStatus(const CString &status);
	void ShowContext(const Json &reply);
	void StartContextRead();

	CStatic m_status;
	CEdit m_context;
	HANDLE m_process = nullptr;
	HANDLE m_thread = nullptr;
	HANDLE m_stdin = nullptr;
	HANDLE m_stdout = nullptr;
	std::string m_sessionId;
	uint64 m_requestId = 0;
	DWORD m_createError = ERROR_SUCCESS;
	std::thread m_worker;
	std::mutex m_workerMutex;
	Json m_workerReply;
	std::string m_workerError;
};

OPENMPT_NAMESPACE_END
