/*
 * AboutDialog.cpp
 * ---------------
 * Purpose: About dialog with credits, system information and a fancy demo effect.
 * Notes  : (currently none)
 * Authors: OpenMPT Devs
 * The OpenMPT source code is released under the BSD license. Read LICENSE for more details.
 */


#include "stdafx.h"
#include "AboutDialog.h"
#include "Localization.h"
#include "HighDPISupport.h"
#include "Image.h"
#include "Mptrack.h"
#include "MPTrackUtil.h"
#include "TrackerSettings.h"
#include "mpt/format/join.hpp"
#include "mpt/string/utility.hpp"
#include "resource.h"
#include "../common/version.h"
#include "../misc/mptWine.h"

#if MPT_MAGIC
#include <gdiplus.h>
#endif


OPENMPT_NAMESPACE_BEGIN


CAboutDlg *CAboutDlg::instance = nullptr;

BEGIN_MESSAGE_MAP(CRippleBitmap, CWnd)
	ON_WM_PAINT()
	ON_WM_ERASEBKGND()
	ON_WM_MOUSEMOVE()
	ON_WM_MOUSEHOVER()
	ON_WM_MOUSELEAVE()
END_MESSAGE_MAP()


CRippleBitmap::CRippleBitmap()
{
#if MPT_MAGIC
	std::unique_ptr<RawGDIDIB> image;
	// An About.png next to the installation overrides the built-in artwork.
	const mpt::PathString aboutFile = theApp.GetInstallPath() + P_("About.png");
	if(!aboutFile.empty())
	{
		auto bitmap = std::make_unique<Gdiplus::Bitmap>(aboutFile.AsNative().c_str(), FALSE);
		if(bitmap->GetLastStatus() == Gdiplus::Ok)
		{
			image = ToRawGDIDIB(*bitmap);
		}
	}
	if(!image)
		image = LoadPixelImage(GetResource(MAKEINTRESOURCE(IDB_MPTRACK), _T("PNG")));
	m_bitmapSrc = std::move(image);
#else
	m_bitmapSrc = LoadPixelImage(GetResource(MAKEINTRESOURCE(IDB_MPTRACK), _T("PNG")));
#endif
	m_bitmapTarget = std::make_unique<RawGDIDIB>(m_bitmapSrc->Width(), m_bitmapSrc->Height());
	m_offset1.assign(m_bitmapSrc->Pixels().size(), 0);
	m_offset2.assign(m_bitmapSrc->Pixels().size(), 0);
	m_frontBuf = m_offset2.data();
	m_backBuf = m_offset1.data();

	// Start with an undistorted copy so the first frame doesn't render blank.
	std::copy(m_bitmapSrc->Pixels().begin(), m_bitmapSrc->Pixels().end(), m_bitmapTarget->Pixels().begin());

	MemsetZero(m_bi);
	m_bi.biSize = sizeof(BITMAPINFOHEADER);
	m_bi.biWidth = m_bitmapSrc->Width();
	m_bi.biHeight = -(int32)m_bitmapSrc->Height();
	m_bi.biPlanes = 1;
	m_bi.biBitCount = 32;
	m_bi.biCompression = BI_RGB;
	m_bi.biSizeImage = m_bitmapSrc->Width() * m_bitmapSrc->Height() * 4;
}


CRippleBitmap::~CRippleBitmap()
{
	if(!m_showMouse)
	{
		ShowCursor(TRUE);
	}
}


void CRippleBitmap::OnMouseMove(UINT nFlags, CPoint point)
{
	// Rate limit in order to avoid too may ripples.
	DWORD now = timeGetTime();
	if(now - m_lastRipple < UPDATE_INTERVAL)
		return;
	m_lastRipple = now;

	// Initiate ripples at cursor location
#if MPT_MAGIC
	const CRect dst = FitRect();
	if(dst.IsRectEmpty())
		return;
	point.x = (point.x - dst.left) * static_cast<int>(m_bitmapSrc->Width()) / dst.Width();
	point.y = (point.y - dst.top) * static_cast<int>(m_bitmapSrc->Height()) / dst.Height();
#else
	point.x = HighDPISupport::ScalePixelsInv(point.x, m_hWnd);
	point.y = HighDPISupport::ScalePixelsInv(point.y, m_hWnd);
#endif
	Limit(point.x, 1, int(m_bitmapSrc->Width()) - 2);
	Limit(point.y, 2, int(m_bitmapSrc->Height()) - 3);
	int32 *p = m_backBuf + point.x + point.y * m_bitmapSrc->Width();
	p[0] += (nFlags & MK_LBUTTON) ? 50 : 150;
	p[0] += (nFlags & MK_MBUTTON) ? 150 : 0;

	int32 w = m_bitmapSrc->Width();
	// Make the initial point of this ripple a bit "fatter".
	p[-1]     += p[0] / 2; p[1]      += p[0] / 2;
	p[-w]     += p[0] / 2; p[w]      += p[0] / 2;
	p[-w - 1] += p[0] / 4; p[-w + 1] += p[0] / 4;
	p[w - 1]  += p[0] / 4; p[w + 1]  += p[0] / 4;

	m_damp = !(nFlags & MK_RBUTTON);
	m_activity = true;

	// Wine will only ever generate MouseLeave message when the message
	// queue is completely empty and the hover timeout has expired.
	// This results in a hidden mouse cursor long after it had already left the
	// control.
	// Avoid hiding the mouse cursor on Wine. Interferring with the users input
	// methods is an absolute no-go.
	if(mpt::OS::Windows::IsWine())
	{
		return;
	}

	TRACKMOUSEEVENT me;
	me.cbSize = sizeof(TRACKMOUSEEVENT);
	me.hwndTrack = m_hWnd;
	me.dwFlags = TME_LEAVE | TME_HOVER;
	me.dwHoverTime = 1500;

	if(TrackMouseEvent(&me) && m_showMouse)
	{
		ShowCursor(FALSE);
		m_showMouse = false;
	}
}


void CRippleBitmap::OnMouseLeave()
{
	if(!m_showMouse)
	{
		ShowCursor(TRUE);
		m_showMouse = true;
	}
}


#if MPT_MAGIC
CRect CRippleBitmap::FitRect() const
{
	CRect client, result;
	GetClientRect(client);
	const int srcW = static_cast<int>(m_bitmapTarget->Width());
	const int srcH = static_cast<int>(m_bitmapTarget->Height());
	if(srcW <= 0 || srcH <= 0 || client.Width() <= 0 || client.Height() <= 0)
		return result;

	// Keep the artwork's aspect ratio and letterbox the remaining space.
	int dstW = client.Width();
	int dstH = static_cast<int>(static_cast<int64>(dstW) * srcH / srcW);
	if(dstH > client.Height())
	{
		dstH = client.Height();
		dstW = static_cast<int>(static_cast<int64>(dstH) * srcW / srcH);
	}
	result.SetRect(client.left + (client.Width() - dstW) / 2, client.top + (client.Height() - dstH) / 2,
	               client.left + (client.Width() - dstW) / 2 + dstW, client.top + (client.Height() - dstH) / 2 + dstH);
	return result;
}
#endif


void CRippleBitmap::OnPaint()
{
	CPaintDC dc(this);

#if MPT_MAGIC
	CRect client;
	GetClientRect(client);

	// Paint into a memory bitmap first so the control never flashes its background.
	CDC memDC;
	CBitmap memBitmap;
	memDC.CreateCompatibleDC(&dc);
	memBitmap.CreateCompatibleBitmap(&dc, client.Width(), client.Height());
	CBitmap *oldBitmap = memDC.SelectObject(&memBitmap);
	memDC.FillSolidRect(client, GetSysColor(COLOR_BTNFACE));

	const CRect dst = FitRect();
	if(!dst.IsRectEmpty())
	{
		const RawGDIDIB &image = *m_bitmapTarget;
		const int oldStretchMode = memDC.SetStretchBltMode(HALFTONE);
		SetBrushOrgEx(memDC.m_hDC, 0, 0, nullptr);
		StretchDIBits(memDC.m_hDC,
			dst.left, dst.top, dst.Width(), dst.Height(),
			0, 0, image.Width(), image.Height(),
			image.Pixels().data(),
			reinterpret_cast<BITMAPINFO *>(&m_bi), DIB_RGB_COLORS, SRCCOPY);
		memDC.SetStretchBltMode(oldStretchMode);
	}

	dc.BitBlt(0, 0, client.Width(), client.Height(), &memDC, 0, 0, SRCCOPY);
	memDC.SelectObject(oldBitmap);
#else
	CRect rect;
	GetClientRect(rect);
	StretchDIBits(dc.m_hDC,
		0, 0, rect.Width(), rect.Height(),
		0, 0, m_bitmapTarget->Width(), m_bitmapTarget->Height(),
		m_bitmapTarget->Pixels().data(),
		reinterpret_cast<BITMAPINFO *>(&m_bi), DIB_RGB_COLORS, SRCCOPY);
#endif
}


bool CRippleBitmap::Animate()
{
	// Were there any pixels being moved in the last frame?
	if(!m_activity)
		return false;

	DWORD now = timeGetTime();
	if(now - m_lastFrame < UPDATE_INTERVAL)
		return true;
	m_lastFrame = now;
	m_activity = false;

	m_frontBuf = (m_frame ? m_offset2 : m_offset1).data();
	m_backBuf = (m_frame ? m_offset1 : m_offset2).data();

	// Spread the ripples...
	const int32 w = m_bitmapSrc->Width(), h = m_bitmapSrc->Height();
	const int32 numPixels = w * (h - 2);
	const int32 *back = m_backBuf + w;
	int32 *front = m_frontBuf + w;
	for(int32 i = numPixels; i != 0; i--, back++, front++)
	{
		(*front) = (back[-1] + back[1] + back[w] + back[-w]) / 2 - (*front);
		if(m_damp) (*front) -= (*front) >> 5;
	}

	// ...and compute the final picture.
	const int32 *offset = m_frontBuf + w;
	const RawGDIDIB::Pixel *pixelIn = m_bitmapSrc->Pixels().data() + w;
	RawGDIDIB::Pixel *pixelOut = m_bitmapTarget->Pixels().data() + w;
	RawGDIDIB::Pixel *limitMin = m_bitmapSrc->Pixels().data(), *limitMax = m_bitmapSrc->Pixels().data() + m_bitmapSrc->Pixels().size() - 1;
	for(int32 i = numPixels; i != 0; i--, pixelIn++, pixelOut++, offset++)
	{
		// Compute pixel displacement
		const int32 xOff = offset[-1] - offset[1];
		const int32 yOff = offset[-w] - offset[w];

		if(xOff | yOff)
		{
			const RawGDIDIB::Pixel *p = pixelIn + xOff + yOff * w;
			Limit(p, limitMin, limitMax);
			// Add a bit of shading depending on how far we're displacing the pixel...
			pixelOut->r = mpt::saturate_cast<uint8>(p->r + (p->r * xOff) / 32);
			pixelOut->g = mpt::saturate_cast<uint8>(p->g + (p->g * xOff) / 32);
			pixelOut->b = mpt::saturate_cast<uint8>(p->b + (p->b * xOff) / 32);
			// ...and mix it with original picture
			pixelOut->r = (pixelOut->r + pixelIn->r) / 2u;
			pixelOut->g = (pixelOut->g + pixelIn->g) / 2u;
			pixelOut->b = (pixelOut->b + pixelIn->b) / 2u;
			// And now some cheap image smoothing...
			pixelOut[-1].r = (pixelOut->r + pixelOut[-1].r) / 2u;
			pixelOut[-1].g = (pixelOut->g + pixelOut[-1].g) / 2u;
			pixelOut[-1].b = (pixelOut->b + pixelOut[-1].b) / 2u;
			pixelOut[-w].r = (pixelOut->r + pixelOut[-w].r) / 2u;
			pixelOut[-w].g = (pixelOut->g + pixelOut[-w].g) / 2u;
			pixelOut[-w].b = (pixelOut->b + pixelOut[-w].b) / 2u;
			m_activity = true;	// Also use this to update activity status...
		} else
		{
			*pixelOut = *pixelIn;
		}
	}

	m_frame = !m_frame;

	InvalidateRect(NULL, FALSE);

	return true;
}


CAboutDlg::~CAboutDlg()
{
	instance = nullptr;
}


void CAboutDlg::OnOK()
{
	instance = nullptr;
	if(m_TimerID != 0)
	{
		KillTimer(m_TimerID);
		m_TimerID = 0;
	}
	DestroyWindow();
	delete this;
}


void CAboutDlg::OnCancel()
{
	OnOK();
}


BOOL CAboutDlg::OnInitDialog()
{
	DialogBase::OnInitDialog();

	mpt::ustring app;
	app += TrFormat(UL_("OpenMPT{} ({}, {} bit)\r\n"), 
			mpt::ToUnicode(mpt::Charset::ASCII, OPENMPT_BUILD_VARIANT_MONIKER),
			mpt::OS::Windows::Name(mpt::OS::Windows::GetProcessArchitecture()),
			mpt::arch_bits)
		+ TrFormat(UL_("Version {}\r\n\r\n"), Build::GetVersionStringSimple())
		+ Build::GetURL(Build::Url::Website) + UL_("\r\n");
	SetDlgItemText(IDC_EDIT3, mpt::ToCString(app));

	m_bmp.SubclassDlgItem(IDC_BITMAP1, this);
	m_bmp.Invalidate(FALSE);  // The static has already painted itself black by now

	m_Tab.InsertItem(TCIF_TEXT, 0, _T("OpenMPT"), 0, 0, 0, 0);
	m_Tab.InsertItem(TCIF_TEXT, 1, LoadResourceString(IDS_ABOUT_TAB_COMPONENTS), 0, 0, 0, 0);
	m_Tab.InsertItem(TCIF_TEXT, 2, LoadResourceString(IDS_ABOUT_TAB_CREDITS), 0, 0, 0, 0);
	m_Tab.InsertItem(TCIF_TEXT, 3, LoadResourceString(IDS_ABOUT_TAB_LICENSE), 0, 0, 0, 0);
	m_Tab.InsertItem(TCIF_TEXT, 4, LoadResourceString(IDS_ABOUT_TAB_RESOURCES), 0, 0, 0, 0);
	if(mpt::OS::Windows::IsWine()) m_Tab.InsertItem(TCIF_TEXT, 5, LoadResourceString(IDS_ABOUT_TAB_WINE), 0, 0, 0, 0);
	m_Tab.SetCurSel(0);

	OnTabChange(nullptr, nullptr);

	if(m_TimerID != 0)
	{
		KillTimer(m_TimerID);
		m_TimerID = 0;
	}
	m_TimerID = SetTimer(TIMERID_ABOUT_DEFAULT, CRippleBitmap::UPDATE_INTERVAL, nullptr);

	return TRUE;
}


void CAboutDlg::OnTimer(UINT_PTR nIDEvent)
{
	if(nIDEvent == m_TimerID)
	{
		m_bmp.Animate();
	}
}


void CAboutDlg::OnTabChange(NMHDR * /*pNMHDR*/ , LRESULT * /*pResult*/ )
{
	m_TabEdit.SetWindowText(mpt::ToCString(mpt::replace(GetTabText(m_Tab.GetCurSel()), U_("\n"), U_("\r\n"))));
}


#ifdef MPT_ENABLE_ARCH_INTRINSICS
static mpt::ustring CPUFeaturesToString(mpt::arch::current::feature_flags procSupport)
{
	std::vector<mpt::ustring> features;
#if MPT_COMPILER_MSVC
#if defined(MPT_ENABLE_ARCH_X86)
	features.push_back(UL_("x86"));
#endif
#if defined(MPT_ENABLE_ARCH_AMD64)
	features.push_back(UL_("amd64"));
#endif
	struct ProcFlag
	{
		decltype(procSupport) flag;
		const mpt::uchar *name;
	};
	static constexpr ProcFlag flags[] =
	{
		{ mpt::arch::current::feature::none, UL_("") },
#if defined(MPT_ENABLE_ARCH_X86) || defined(MPT_ENABLE_ARCH_AMD64)
		{ mpt::arch::x86::feature::mmx, UL_("mmx") },
		{ mpt::arch::x86::feature::sse, UL_("sse") },
		{ mpt::arch::x86::feature::sse2, UL_("sse2") },
		{ mpt::arch::x86::feature::sse3, UL_("sse3") },
		{ mpt::arch::x86::feature::ssse3, UL_("ssse3") },
		{ mpt::arch::x86::feature::sse4_1, UL_("sse4.1") },
		{ mpt::arch::x86::feature::sse4_2, UL_("sse4.2") },
		{ mpt::arch::x86::feature::avx, UL_("avx") },
		{ mpt::arch::x86::feature::avx2, UL_("avx2") },
#endif
	};
	for(const auto &f : flags)
	{
		if(procSupport & f.flag) features.push_back(f.name);
	}
#else
	MPT_UNUSED_VARIABLE(procSupport);
#endif
	return mpt::join_format(features, U_(" "));
}
#endif // MPT_ENABLE_ARCH_INTRINSICS


mpt::ustring CAboutDlg::GetTabText(int tab)
{
	const mpt::ustring lf = UL_("\n");
	const mpt::ustring yes = TrU(UL_("yes"));
	const mpt::ustring no = TrU(UL_("no"));
#ifdef MPT_ENABLE_ARCH_INTRINSICS
	const mpt::arch::current::cpu_info CPUInfo = mpt::arch::get_cpu_info();
#endif // MPT_ENABLE_ARCH_INTRINSICS
	mpt::ustring text;
	switch(tab)
	{
		case 0:
			text = TrU(UL_("OpenMPT - Open ModPlug Tracker\n\n"))
				+ TrFormat(UL_("Version: {}\n"), Build::GetVersionStringExtended())
				+ TrFormat(UL_("Source Code: {}\n"), SourceInfo::Current().GetUrlWithRevision() + UL_(" ") + SourceInfo::Current().GetStateString())
				+ TrFormat(UL_("Build Date: {}\n"), Build::GetBuildDateString())
				+ TrFormat(UL_("Compiler: {}\n"), Build::GetBuildCompilerString())
				+ TrFormat(UL_("Architecture: {}\n"), mpt::OS::Windows::Name(mpt::OS::Windows::GetProcessArchitecture()))
				+ TrFormat(UL_("Required Windows Kernel Level: {}\n"), mpt::OS::Windows::Version::GetName(mpt::OS::Windows::Version::GetMinimumKernelLevel()))
				+ TrFormat(UL_("Required Windows API Level: {}\n"), mpt::OS::Windows::Version::GetName(mpt::OS::Windows::Version::GetMinimumAPILevel()));
			{
				text += TrU(UL_("Required CPU features: "));
				std::vector<mpt::ustring> features;
				#ifdef MPT_ENABLE_ARCH_INTRINSICS
					#if MPT_ARCH_AMD64
						features.push_back(UL_("x86-64"));
						if(mpt::arch::current::assumed_features() & mpt::arch::current::feature::avx) features.push_back(UL_("avx"));
						if(mpt::arch::current::assumed_features() & mpt::arch::current::feature::avx2) features.push_back(UL_("avx2"));
					#elif MPT_ARCH_X86
						if(mpt::arch::current::assumed_features() & mpt::arch::current::feature::sse) features.push_back(UL_("sse"));
						if(mpt::arch::current::assumed_features() & mpt::arch::current::feature::sse2) features.push_back(UL_("sse2"));
						if(mpt::arch::current::assumed_features() & mpt::arch::current::feature::avx) features.push_back(UL_("avx"));
						if(mpt::arch::current::assumed_features() & mpt::arch::current::feature::avx2) features.push_back(UL_("avx2"));
					#endif
				#endif
				text += mpt::join_format(features, U_(" "));
				text += lf;
			}
#ifdef MPT_ENABLE_ARCH_INTRINSICS
			text += TrFormat(UL_("Optional CPU features used: {}\n"), CPUFeaturesToString(CPU::GetEnabledFeatures()));
#endif // MPT_ENABLE_ARCH_INTRINSICS
			text += lf;
			text += TrFormat(UL_("System Architecture: {}\n"), mpt::OS::Windows::Name(mpt::OS::Windows::GetHostArchitecture()));
#ifdef MPT_ENABLE_ARCH_INTRINSICS
#if MPT_ARCH_X86 || MPT_ARCH_AMD64
			text += TrFormat(UL_("CPU: {}, Family {}, Model {}, Stepping {} ({}/{})\n"),  mpt::ToUnicode(mpt::Charset::ASCII, (CPUInfo.get_vendor_string().length() > 0) ? CPUInfo.get_vendor_string() : std::string("Generic"))
				, CPUInfo.get_family()
				, CPUInfo.get_model()
				, CPUInfo.get_stepping()
				, mpt::ToUnicode(mpt::Charset::ASCII, CPUInfo.get_vendor_string())
				, mpt::ufmt::hex0<8>(CPUInfo.get_cpuid())
				);
			text += TrFormat(UL_("CPU Name: {}\n"), mpt::ToUnicode(mpt::Charset::ASCII, (CPUInfo.get_brand_string().length() > 0) ? CPUInfo.get_brand_string() : std::string("")));
#endif
			text += TrFormat(UL_("Available CPU features: {}\n"), CPUFeaturesToString(CPUInfo.get_features()));
#endif // MPT_ENABLE_ARCH_INTRINSICS
			text += TrFormat(UL_("Operating System: {}\n\n"), mpt::OS::Windows::Version::GetCurrentName());
			text += TrFormat(UL_("OpenMPT Install Path{1}: {0}\n"), theApp.GetInstallPath(), theApp.IsPortableMode() ? UV_(" (portable)") : UV_(""));
			text += TrFormat(UL_("OpenMPT Executable Path{1}: {0}\n"), theApp.GetInstallBinArchPath(), theApp.IsPortableMode() ? UV_(" (portable)") : UV_(""));
			text += TrFormat(UL_("Settings{1}: {0}\n"), theApp.GetConfigFileName(), theApp.IsPortableMode() ? UV_(" (portable)") : UV_(""));
			break;
		case 1:
			{
			std::vector<std::string> components = ComponentManager::Instance()->GetRegisteredComponents();
			if(!TrackerSettings::Instance().ComponentsKeepLoaded)
				{
					text += TrU(UL_("Components are loaded and unloaded as needed.\n\n"));
					for(const auto &component : components)
					{
						ComponentInfo info = ComponentManager::Instance()->GetComponentInfo(component);
						mpt::ustring name = mpt::ToUnicode(mpt::Charset::ASCII, (info.name.substr(0, 9) == "Component") ? info.name.substr(9) : info.name);
						if(!info.settingsKey.empty())
						{
							name = mpt::ToUnicode(mpt::Charset::ASCII, info.settingsKey);
						}
						text += name + lf;
					}
				} else
				{
					for(int available = 1; available >= 0; --available)
					{
						if(available)
						{
							text += TrU(UL_("Loaded Components:\n"));
						} else
						{
							text += TrU(UL_("\nUnloaded Components:\n"));
						}
						for(const auto &component : components)
						{
							ComponentInfo info = ComponentManager::Instance()->GetComponentInfo(component);
							if(available  && info.state != ComponentStateAvailable) continue;
							if(!available && info.state == ComponentStateAvailable) continue;
							mpt::ustring name = mpt::ToUnicode(mpt::Charset::ASCII, (info.name.substr(0, 9) == "Component") ? info.name.substr(9) : info.name);
							if(!info.settingsKey.empty())
							{
								name = mpt::ToUnicode(mpt::Charset::ASCII, info.settingsKey);
							}
							text += TrFormat(UL_("{}: {}"),  name
								, info.state == ComponentStateAvailable ? TrU(UL_("ok")) :
									info.state == ComponentStateUnavailable? TrU(UL_("missing")) :
									info.state == ComponentStateUnintialized ? TrU(UL_("not loaded")) :
									info.state == ComponentStateBlocked ? TrU(UL_("blocked")) :
									info.state == ComponentStateUnregistered ? TrU(UL_("unregistered")) :
									TrU(UL_("unknown"))
								);
							if(info.type != ComponentTypeUnknown)
							{
								text += TrFormat(UL_(" ({})"),  info.type == ComponentTypeBuiltin ? TrU(UL_("builtin")) :
										info.type == ComponentTypeSystem ? TrU(UL_("system")) :
										info.type == ComponentTypeSystemInstallable ? TrU(UL_("system, optional")) :
										info.type == ComponentTypeBundled ? TrU(UL_("bundled")) :
										info.type == ComponentTypeForeign ? TrU(UL_("foreign")) :
										TrU(UL_("unknown"))
									);
							}
							text += lf;
						}
					}
				}
			}
			break;
		case 2:
			text += Build::GetFullCreditsString();
			break;
		case 3:
			text += Build::GetLicenseString();
			break;
		case 4:
			text += TrU(UL_("Website:\n")) + Build::GetURL(Build::Url::Website);
			text += TrU(UL_("\n\nForum:\n")) + Build::GetURL(Build::Url::Forum);
			text += TrU(UL_("\n\nBug Tracker:\n")) + Build::GetURL(Build::Url::Bugtracker);
			text += TrU(UL_("\n\nUpdates:\n")) + Build::GetURL(Build::Url::Updates);
			break;
		case 5:
			try
			{
				if(!theApp.GetWineIntegration())
				{
					text += TrU(UL_("Wine integration not available.\n"));
				} else
				{

					mpt::Wine::Context & wine = *theApp.GetWineIntegration();
					
					text += TrFormat(UL_("Windows: {}\n"),  mpt::osinfo::windows::Version::Current().IsWindows() ? yes : no
						);
					text += TrFormat(UL_("Windows version: {}\n"),  
						mpt::osinfo::windows::Version::Current().IsAtLeast(mpt::osinfo::windows::Version::Win10, 22000) ? TrU(UL_("Windows 11")) :
						mpt::osinfo::windows::Version::Current().IsAtLeast(mpt::osinfo::windows::Version::Win10) ? TrU(UL_("Windows 10")) :
						mpt::osinfo::windows::Version::Current().IsAtLeast(mpt::osinfo::windows::Version::Win81) ? TrU(UL_("Windows 8.1")) :
						mpt::osinfo::windows::Version::Current().IsAtLeast(mpt::osinfo::windows::Version::Win8) ? TrU(UL_("Windows 8")) :
						mpt::osinfo::windows::Version::Current().IsAtLeast(mpt::osinfo::windows::Version::Win7) ? TrU(UL_("Windows 7")) :
						mpt::osinfo::windows::Version::Current().IsAtLeast(mpt::osinfo::windows::Version::WinVista) ? TrU(UL_("Windows Vista")) :
						mpt::osinfo::windows::Version::Current().IsAtLeast(mpt::osinfo::windows::Version::WinXP) ? TrU(UL_("Windows XP")) :
						mpt::osinfo::windows::Version::Current().IsAtLeast(mpt::osinfo::windows::Version::Win2000) ? TrU(UL_("Windows 2000")) :
						mpt::osinfo::windows::Version::Current().IsAtLeast(mpt::osinfo::windows::Version::WinNT4) ? TrU(UL_("Windows NT4")) :
						TrU(UL_("unknown"))
						);
					text += TrFormat(UL_("Windows original: {}\n"),  mpt::OS::Windows::IsOriginal() ? yes : no
						);

					text += UL_("\n");

					text += TrFormat(UL_("Wine: {}\n"),  mpt::OS::Windows::IsWine() ? yes : no
						);
					text += TrFormat(UL_("Wine Version: {}\n"),  mpt::ToUnicode(mpt::Charset::UTF8, wine.VersionContext().RawVersion())
						);
					text += TrFormat(UL_("Wine Build ID: {}\n"),  mpt::ToUnicode(mpt::Charset::UTF8, wine.VersionContext().RawBuildID())
						);
					text += TrFormat(UL_("Wine Host Sys Name: {}\n"),  mpt::ToUnicode(mpt::Charset::UTF8, wine.VersionContext().RawHostSysName())
						);
					text += TrFormat(UL_("Wine Host Release: {}\n"),  mpt::ToUnicode(mpt::Charset::UTF8, wine.VersionContext().RawHostRelease())
						);

					text += UL_("\n");

					text += TrFormat(UL_("uname -m: {}\n"),  mpt::ToUnicode(mpt::Charset::UTF8, wine.Uname_m())
						);
					text += TrFormat(UL_("HOME: {}\n"),  mpt::ToUnicode(mpt::Charset::UTF8, wine.HOME())
						);
					text += TrFormat(UL_("XDG_DATA_HOME: {}\n"),  mpt::ToUnicode(mpt::Charset::UTF8, wine.XDG_DATA_HOME())
						);
					text += TrFormat(UL_("XDG_CACHE_HOME: {}\n"),  mpt::ToUnicode(mpt::Charset::UTF8, wine.XDG_CACHE_HOME())
						);
					text += TrFormat(UL_("XDG_CONFIG_HOME: {}\n"),  mpt::ToUnicode(mpt::Charset::UTF8, wine.XDG_CONFIG_HOME())
						);

					text += UL_("\n");

					text += TrFormat(UL_("OpenMPT folder: {}\n"),  theApp.GetInstallPath().ToUnicode()
						);
					text += TrFormat(UL_("OpenMPT folder (host): {}\n"),  mpt::ToUnicode(mpt::Charset::UTF8, wine.PathToPosix(theApp.GetInstallPath()))
						);
					text += TrFormat(UL_("OpenMPT config folder: {}\n"),  theApp.GetConfigPath().ToUnicode()
						);
					text += TrFormat(UL_("OpenMPT config folder (host): {}\n"),  mpt::ToUnicode(mpt::Charset::UTF8, wine.PathToPosix(theApp.GetConfigPath()))
						);
					text += TrFormat(UL_("Host root: {}\n"),  wine.PathToWindows("/").ToUnicode()
						);

				}
			} catch(const mpt::Wine::Exception & e)
			{
				text += UL_("Exception: ") + mpt::get_exception_text<mpt::ustring>(e) + UL_("\n");
			}
			break;
	}
	return text;
}


void CAboutDlg::DoDataExchange(CDataExchange* pDX)
{
	DialogBase::DoDataExchange(pDX);
	DDX_Control(pDX, IDC_TABABOUT, m_Tab);
	DDX_Control(pDX, IDC_EDITABOUT, m_TabEdit);
}


BEGIN_MESSAGE_MAP(CAboutDlg, DialogBase)
	ON_WM_TIMER()
	ON_NOTIFY(TCN_SELCHANGE, IDC_TABABOUT, &CAboutDlg::OnTabChange)
END_MESSAGE_MAP()


OPENMPT_NAMESPACE_END
