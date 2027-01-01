/*
 * ModuleManagerDlg.h
 * ------------------
 * Purpose: Lists installed modules and lets the user enable / disable, import
 *          and remove them. The dialog is built at runtime so that it does not
 *          depend on resources of the (optional) language satellite DLL.
 * Notes  : Changes to the module directory take effect on the next start.
 * Authors: OpenMPT Devs
 * The OpenMPT source code is released under the BSD license. Read LICENSE for more details.
 */


#pragma once

#include "openmpt/all/BuildSettings.hpp"

#include "ModuleHost.h"

#include <map>
#include <set>
#include <vector>

OPENMPT_NAMESPACE_BEGIN

class CModuleManagerDlg : public CDialog
{
public:
	CModuleManagerDlg() = default;
	INT_PTR Show(CWnd *parent);

protected:
	BOOL OnInitDialog() override;
	void OnCancel() override;

	afx_msg void OnToggleModule();
	afx_msg void OnRemoveModule();
	afx_msg void OnImportModule();
	afx_msg void OnOpenModuleDirectory();
	afx_msg void OnListItemChanged(NMHDR *pNMHDR, LRESULT *pResult);
	DECLARE_MESSAGE_MAP()

private:
	struct Row
	{
		mpt::ustring id;
		mpt::ustring name;
		mpt::ustring version;
		mpt::ustring type;
		mpt::ustring state;
		mpt::ustring path;
		mpt::ustring detail;
		bool enabled = true;
		bool pending = false;
		bool loaded = false;	// Functional module currently mapped into this process.
	};

	void ReloadList();
	void UpdateButtons();
	int SelectedRow() const;
	Row BuildRow(const ModuleHost::ModuleInfo &module) const;

	// Pending changes applied on the next start.
	std::map<mpt::ustring, bool> m_pendingEnabled;
	std::set<mpt::ustring> m_removed;
	std::vector<Row> m_pendingImports;
	std::vector<Row> m_rows;

	CListCtrl m_list;
	CButton m_toggle;
	CButton m_remove;
	CButton m_import;
	CButton m_openDir;
	CButton m_close;
	CStatic m_hint;
	CStatic m_detail;
};

OPENMPT_NAMESPACE_END
