#include "KhaosMenu.h"
#include "MislMotion.h"
#include "Log.h"
#include <windows.h>
#include <d3d9.h>
#include <stdint.h>
#include <math.h>
#include <vector>
#include <string.h>

struct KHAOS_PluginInfo { unsigned int apiVersion, structSize, flags; const char *pluginId, *displayName, *category, *dllName, *originalHotkey, *description; };

namespace {
const int kCell = 32, kCols = 16, kRows = 8, kAtlasW = kCell*kCols, kAtlasH = kCell*kRows;
const int kSolid = 127;
const DWORD kFvf = D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1;
struct Vertex { float x,y,z,rhw; DWORD color; float u,v; };
volatile LONG g_open = 0;
volatile LONG g_hosted = 0;
volatile LONG g_monitorOpen = 0;
HWND g_monitorHwnd = NULL;
HANDLE g_monitorThread = NULL;
int g_tab = 0; // 0 = Locomocao & Clips, 1 = Fisica & Motion Matching
int g_group = kMislRun, g_phase = kMislLoop;
int g_editFocus = 0; // Tab 0: 0=speed, 1=trim start, 2=trim end, 3=direction smooth
int g_physRow = 0;   // Tab 1: 0=MM, 1=SpeedMatch, 2=HalfLife, 3=Lean, 4=Slope, 5=TurnDeg
CRITICAL_SECTION g_uiCriticalSection;
volatile LONG g_uiCriticalSectionState = 0;
int g_width = 0, g_height = 0;
int g_panelX = 0, g_panelY = 0, g_panelW = 700, g_panelH = 560;
int g_dragDX = 0, g_dragDY = 0;
bool g_positioned = false, g_dragging = false, g_resizing = false, g_savedFlash = false;
bool g_mouseCapturedByUi = false;
int g_trimDragging = -1;
IDirect3DDevice9 *g_device = NULL;
IDirect3DTexture9 *g_atlas = NULL;
float g_advance[128] = {};
std::vector<Vertex> g_vertices;
bool g_atlasFailedLogged = false, g_renderLogged = false, g_drawFailedLogged = false;
bool g_queryLogged = false, g_callbackLogged = false, g_openFrameLogged = false, g_noDeviceLogged = false, g_smallViewportLogged = false;
bool g_atlasBuiltLogged = false, g_beginSceneLogged = false;
bool g_keyRouteLogged = false;
SHORT g_polledKeys[256] = {};
const char *g_groups[] = { "Parado / viradas", "Walk (base opcional)", "Run (trote / WASD)", "Sprint (Shift + WASD)" };
const char *g_phases[] = { "Inicio", "Ciclo", "Paragem", "Transicao" };

void EnsureUiCriticalSection()
{
	const LONG state = InterlockedCompareExchange(&g_uiCriticalSectionState, 1, 0);
	if(state == 0) { InitializeCriticalSection(&g_uiCriticalSection); InterlockedExchange(&g_uiCriticalSectionState, 2); }
	else while(InterlockedCompareExchange(&g_uiCriticalSectionState, 0, 0) != 2) Sleep(0);
}
struct UiLock { UiLock() { EnsureUiCriticalSection(); EnterCriticalSection(&g_uiCriticalSection); } ~UiLock() { LeaveCriticalSection(&g_uiCriticalSection); } };

const UINT kMonitorSetOpen = WM_APP + 0x341;
LRESULT CALLBACK MonitorWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	if(msg==kMonitorSetOpen) {
		ShowWindow(hwnd,wp?SW_SHOWNOACTIVATE:SW_HIDE);
		if(wp) SetWindowPos(hwnd,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE|SWP_SHOWWINDOW);
		return 0;
	}
	if(msg==WM_ERASEBKGND) return 1;
	if(msg==WM_TIMER) { InvalidateRect(hwnd,NULL,FALSE); return 0; }
	if(msg==WM_CLOSE) { InterlockedExchange(&g_monitorOpen,0); ShowWindow(hwnd,SW_HIDE); _MESSAGE("MISL monitor: closed independently"); return 0; }
	if(msg==WM_PAINT) {
		PAINTSTRUCT ps; HDC screenDc=BeginPaint(hwnd,&ps);
		RECT rc; GetClientRect(hwnd,&rc);
		const int w = rc.right > 60 ? rc.right : 60;
		const int h = rc.bottom > 60 ? rc.bottom : 60;

		HDC dc = CreateCompatibleDC(screenDc);
		HBITMAP bmp = CreateCompatibleBitmap(screenDc, w, h);
		HGDIOBJ oldBmp = (dc && bmp) ? SelectObject(dc, bmp) : NULL;
		HDC drawDc = (dc && bmp) ? dc : screenDc;

		HBRUSH bg=CreateSolidBrush(RGB(18,22,29)); FillRect(drawDc,&rc,bg); DeleteObject(bg);
		SetBkMode(drawDc,TRANSPARENT);

		HFONT fTitle=CreateFontA(19,0,0,0,FW_BOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH|FF_DONTCARE,"Segoe UI");
		HFONT fSub=CreateFontA(15,0,0,0,FW_SEMIBOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH|FF_DONTCARE,"Segoe UI");
		HFONT fBody=CreateFontA(14,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH|FF_DONTCARE,"Segoe UI");
		HFONT fMono=CreateFontA(14,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH|FF_DONTCARE,"Consolas");
		HGDIOBJ oldFont=fTitle?SelectObject(drawDc,fTitle):NULL;

		MislMotionTelemetry t; MislMotionGetTelemetry(&t);

		// Header bar
		RECT hdrRc = {0, 0, w, 42};
		HBRUSH hdrBr = CreateSolidBrush(RGB(25,31,41)); FillRect(drawDc,&hdrRc,hdrBr); DeleteObject(hdrBr);
		SetTextColor(drawDc,RGB(224,196,132));
		const char * title="MISL MOTION LE - MONITOR AO VIVO";
		TextOutA(drawDc,16,11,title,(int)strlen(title));

		// Status badge
		const char * badgeText = !t.ready ? "A CARREGAR" : (t.active ? "ATIVO (MISL)" : "NATIVO (SKYRIM)");
		COLORREF badgeCol = !t.ready ? RGB(130,130,140) : (t.active ? RGB(46,138,87) : RGB(156,108,42));
		RECT badgeRc = {w - 156, 8, w - 14, 34};
		HBRUSH badgeBr = CreateSolidBrush(badgeCol); FillRect(drawDc,&badgeRc,badgeBr); DeleteObject(badgeBr);
		if(fSub) SelectObject(drawDc,fSub);
		SetTextColor(drawDc,RGB(255,255,255));
		DrawTextA(drawDc,badgeText,-1,&badgeRc,DT_CENTER|DT_VCENTER|DT_SINGLELINE);

		const int pad = 16;
		const int barW = (w - pad*2) > 80 ? (w - pad*2) : 80;

		if(!t.ready) {
			if(fBody) SelectObject(drawDc,fBody);
			SetTextColor(drawDc,RGB(220,225,232));
			const char * msgLoad = "A carregar base MISMotionMatching.misl... Entre no jogo para iniciar.";
			TextOutA(drawDc,pad,60,msgLoad,(int)strlen(msgLoad));
		} else if(!t.active) {
			const char * motivo = "Parado / sem movimento";
			if(_stricmp(t.handoffReason,"combat")==0) motivo = "Em combate / arma sacada (nativo)";
			else if(_stricmp(t.handoffReason,"tudm_dodge")==0) motivo = "Esquiva TUDM ativa (nativo)";
			else if(_stricmp(t.handoffReason,"airborne")==0) motivo = "No ar / salto (nativo)";
			else if(_stricmp(t.handoffReason,"swimming")==0) motivo = "Natacao (nativo)";
			else if(_stricmp(t.handoffReason,"sneaking")==0) motivo = "Furtivo / agachado (nativo)";
			else if(_stricmp(t.handoffReason,"mounted")==0) motivo = "Montado (nativo)";
			else if(_stricmp(t.handoffReason,"menu")==0) motivo = "Menu aberto";
			else if(_stricmp(t.handoffReason,"disabled")==0) motivo = "Grupo desativado no KHA-OS";

			if(fSub) SelectObject(drawDc,fSub);
			SetTextColor(drawDc,RGB(235,205,140));
			char s1[180]; _snprintf_s(s1,sizeof(s1),_TRUNCATE,"Motivo: %s", motivo);
			TextOutA(drawDc,pad,54,s1,(int)strlen(s1));

			if(fBody) SelectObject(drawDc,fBody);
			SetTextColor(drawDc,RGB(175,195,215));
			char s2[180]; _snprintf_s(s2,sizeof(s2),_TRUNCATE,"Velocidade: %.0f u/s   |   Inclinacao do terreno: %+.1f deg (%s)", t.speedXY, t.slopeDegrees, t.terrainName);
			TextOutA(drawDc,pad,82,s2,(int)strlen(s2));
		} else {
			const char * gaitPt = t.gaitName;
			if(_stricmp(t.gaitName,"Run")==0) gaitPt="Corrida (Run)";
			else if(_stricmp(t.gaitName,"Sprint")==0) gaitPt="Sprint";
			else if(_stricmp(t.gaitName,"Walk")==0) gaitPt="Caminhada (Walk)";
			else if(_stricmp(t.gaitName,"Idle")==0) gaitPt="Parado (Idle)";
			else if(_stricmp(t.gaitName,"Transition")==0) gaitPt="Transicao";

			const char * kindPt = t.kindName;
			if(_stricmp(t.kindName,"Loop")==0) kindPt="Ciclo";
			else if(_stricmp(t.kindName,"Start")==0) kindPt="Inicio";
			else if(_stricmp(t.kindName,"Stop")==0) kindPt="Paragem";
			else if(_stricmp(t.kindName,"Turn")==0) kindPt="Virada";

			const char * terPt = "Plano";
			if(_stricmp(t.terrainName,"uphill")==0) terPt="Subida";
			else if(_stricmp(t.terrainName,"downhill")==0) terPt="Descida";

			// Row 1: Gait / Kind / Terrain
			if(fSub) SelectObject(drawDc,fSub);
			SetTextColor(drawDc,RGB(235,239,245));
			char row1[180];
			_snprintf_s(row1,sizeof(row1),_TRUNCATE,"Modo: %s   |   Fase: %s   |   Terreno: %s (%+.1f deg)", gaitPt, kindPt, terPt, t.slopeDegrees);
			TextOutA(drawDc,pad,52,row1,(int)strlen(row1));

			// Row 2: Clip ID
			if(fMono) SelectObject(drawDc,fMono);
			SetTextColor(drawDc,RGB(150,210,185));
			char row2[180];
			_snprintf_s(row2,sizeof(row2),_TRUNCATE,"Animacao: %s", t.clipId);
			RECT clipRc = {pad, 76, w - pad, 96};
			DrawTextA(drawDc,row2,-1,&clipRc,DT_LEFT|DT_SINGLELINE|DT_END_ELLIPSIS);

			// Row 3: Speed bar
			if(fBody) SelectObject(drawDc,fBody);
			SetTextColor(drawDc,RGB(185,205,225));
			char row3[180];
			_snprintf_s(row3,sizeof(row3),_TRUNCATE,"Velocidade: %.0f / %.0f u/s   |   Ritmo do Clip: %.2fx", t.speedXY, t.desiredSpeed, t.playbackRate);
			TextOutA(drawDc,pad,102,row3,(int)strlen(row3));

			RECT sTrack={pad,123,pad+barW,131};
			HBRUSH trBr=CreateSolidBrush(RGB(40,48,60)); FillRect(drawDc,&sTrack,trBr); DeleteObject(trBr);
			float spFrac = t.speedXY / 520.0f; if(spFrac<0)spFrac=0; if(spFrac>1)spFrac=1;
			RECT sFill={pad,123,pad+(int)(barW*spFrac),131};
			HBRUSH sfBr=CreateSolidBrush(RGB(92,175,230)); FillRect(drawDc,&sFill,sfBr); DeleteObject(sfBr);

			// Row 4: Lean & Yaw
			SetTextColor(drawDc,RGB(224,196,132));
			char row4[180];
			_snprintf_s(row4,sizeof(row4),_TRUNCATE,"Inclinacao do Corpo: Frente %+.1f deg  |  Lateral %+.1f deg  |  Giro Tronco: %+.1f deg",
				t.leanPitchDeg, t.leanRollDeg, t.bodyYawOffsetDeg);
			TextOutA(drawDc,pad,142,row4,(int)strlen(row4));

			// Row 5: Selection / Match Quality
			char row5[180];
			if(t.queryMs <= 0.0001f && t.matchScore <= 0.0001f) {
				SetTextColor(drawDc,RGB(115,215,145));
				_snprintf_s(row5,sizeof(row5),_TRUNCATE,"Selecao: 8 Direcoes (Loop limpo)   |   Frame %d / %d (%d%%)",
					t.frameIndex, t.frameCount, (int)(t.progressPct+0.5f));
			} else {
				const char * qual = "Otima";
				COLORREF qCol = RGB(115,215,145);
				if(t.matchScore > 25.0f) { qual = "Ruim (Score alto)"; qCol = RGB(235,105,105); }
				else if(t.matchScore > 8.0f) { qual = "Media"; qCol = RGB(235,195,95); }
				SetTextColor(drawDc,qCol);
				_snprintf_s(row5,sizeof(row5),_TRUNCATE,"Motion Matching: %s (Score: %.2f | %.2f ms)   |   Frame %d / %d (%d%%)",
					qual, t.matchScore, t.queryMs, t.frameIndex, t.frameCount, (int)(t.progressPct+0.5f));
			}
			TextOutA(drawDc,pad,166,row5,(int)strlen(row5));

			// Clip progress bar
			RECT bar={pad,190,pad+barW,202};
			HBRUSH track=CreateSolidBrush(RGB(44,52,64)); FillRect(drawDc,&bar,track); DeleteObject(track);
			int pct=(int)(t.progressPct+0.5f); if(pct<0)pct=0; if(pct>100)pct=100;
			RECT fill={pad,190,pad+barW*pct/100,202};
			HBRUSH fbr=CreateSolidBrush(RGB(143,209,176)); FillRect(drawDc,&fill,fbr); DeleteObject(fbr);

			// L / R foot contact bars
			const int halfW = (barW - 12) / 2;
			RECT lBox={pad,214,pad+halfW,236}, rBox={pad+halfW+12,214,pad+barW,236};
			HBRUSH cTrack=CreateSolidBrush(RGB(38,44,54));
			FillRect(drawDc,&lBox,cTrack); FillRect(drawDc,&rBox,cTrack);
			DeleteObject(cTrack);

			HBRUSH lFill=CreateSolidBrush(t.contactL>0.5f?RGB(56,160,96):RGB(74,92,112));
			HBRUSH rFill=CreateSolidBrush(t.contactR>0.5f?RGB(56,160,96):RGB(74,92,112));
			RECT lf=lBox; lf.right=lf.left+(int)((lBox.right-lBox.left)*(t.contactL<0?0:(t.contactL>1?1:t.contactL)));
			RECT rf=rBox; rf.right=rf.left+(int)((rBox.right-rBox.left)*(t.contactR<0?0:(t.contactR>1?1:t.contactR)));
			FillRect(drawDc,&lf,lFill); FillRect(drawDc,&rf,rFill);
			DeleteObject(lFill); DeleteObject(rFill);

			SetTextColor(drawDc,RGB(240,242,246));
			DrawTextA(drawDc,t.contactL>0.5f?"Pe Esquerdo (L): APOIADO":"Pe Esquerdo (L): NO AR",-1,&lBox,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
			DrawTextA(drawDc,t.contactR>0.5f?"Pe Direito (R): APOIADO":"Pe Direito (R): NO AR",-1,&rBox,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
		}

		if(dc && bmp) {
			BitBlt(screenDc, 0, 0, w, h, dc, 0, 0, SRCCOPY);
			SelectObject(dc, oldBmp);
			DeleteObject(bmp);
			DeleteDC(dc);
		}
		if(oldFont) SelectObject(drawDc,oldFont);
		if(fTitle) DeleteObject(fTitle);
		if(fSub) DeleteObject(fSub);
		if(fBody) DeleteObject(fBody);
		if(fMono) DeleteObject(fMono);
		EndPaint(hwnd,&ps); return 0;
	}
	return DefWindowProcA(hwnd,msg,wp,lp);
}
DWORD WINAPI MonitorWindowThread(LPVOID)
{
	const char * cls="MISLMotionLE_MonitorWindow";
	WNDCLASSEXA wc={sizeof(wc)}; wc.lpfnWndProc=MonitorWndProc; wc.hInstance=GetModuleHandleA(NULL); wc.lpszClassName=cls; wc.hCursor=LoadCursor(NULL,IDC_ARROW); wc.hbrBackground=(HBRUSH)(COLOR_WINDOW+1);
	RegisterClassExA(&wc);
	g_monitorHwnd=CreateWindowExA(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,cls,"MISL Motion Live Monitor",WS_OVERLAPPED|WS_CAPTION|WS_THICKFRAME|WS_SYSMENU,80,80,680,295,NULL,NULL,wc.hInstance,NULL);
	if(!g_monitorHwnd) { _MESSAGE("MISL monitor: independent window creation failed (%u)",GetLastError()); return 0; }
	SetTimer(g_monitorHwnd,1,80,NULL);
	if(InterlockedCompareExchange(&g_monitorOpen,0,0)) ShowWindow(g_monitorHwnd,SW_SHOWNOACTIVATE);
	MSG msg; while(GetMessageA(&msg,NULL,0,0)>0) { TranslateMessage(&msg); DispatchMessageA(&msg); }
	return 0;
}
void EnsureMonitorWindow()
{
	if(!g_monitorThread) { g_monitorThread=CreateThread(NULL,0,MonitorWindowThread,NULL,0,NULL); if(g_monitorThread) CloseHandle(g_monitorThread); }
}
void SetMonitorOpen(bool open)
{
	InterlockedExchange(&g_monitorOpen,open?1:0);
	if(g_monitorHwnd) PostMessageA(g_monitorHwnd,kMonitorSetOpen,open?1:0,0);
}

bool BuildAtlas(IDirect3DDevice9 *device)
{
	HDC dc = CreateCompatibleDC(NULL);
	if(!dc) return false;
	BITMAPINFO info = {};
	info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	info.bmiHeader.biWidth = kAtlasW; info.bmiHeader.biHeight = -kAtlasH;
	info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32; info.bmiHeader.biCompression = BI_RGB;
	void *bits = NULL;
	HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, NULL, 0);
	if(!bitmap || !bits) { DeleteDC(dc); return false; }
	HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
	HFONT font = CreateFontW(-22,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_TT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH|FF_DONTCARE,L"Segoe UI");
	if(!font) font = CreateFontW(-22,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_TT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH|FF_DONTCARE,L"Arial");
	HGDIOBJ oldFont = font ? SelectObject(dc,font) : NULL;
	SetBkMode(dc,TRANSPARENT); SetTextColor(dc,RGB(255,255,255));
	memset(bits,0,(size_t)kAtlasW*kAtlasH*4);
	for(int ch=32; ch<=126; ++ch) {
		const int x=(ch%kCols)*kCell, y=(ch/kCols)*kCell;
		const wchar_t wc=(wchar_t)ch;
		TextOutW(dc,x+3,y+2,&wc,1);
		SIZE extent={};
		if(GetTextExtentPoint32W(dc,&wc,1,&extent)) g_advance[ch]=(float)extent.cx;
		else g_advance[ch]=12.0f;
	}
	GdiFlush();
	const int sx=(kSolid%kCols)*kCell, sy=(kSolid/kCols)*kCell;
	for(int y=0;y<kCell;++y) for(int x=0;x<kCell;++x) ((DWORD*)bits)[(size_t)(sy+y)*kAtlasW+sx+x]=0x00FFFFFF;
	bool ok = SUCCEEDED(device->CreateTexture(kAtlasW,kAtlasH,1,0,D3DFMT_A8R8G8B8,D3DPOOL_MANAGED,&g_atlas,NULL)) && g_atlas;
	if(ok) {
		D3DLOCKED_RECT lock={};
		if(SUCCEEDED(g_atlas->LockRect(0,&lock,NULL,0))) {
			const DWORD *src=(const DWORD*)bits;
			for(int y=0;y<kAtlasH;++y) {
				DWORD *dst=(DWORD*)((BYTE*)lock.pBits+(size_t)y*lock.Pitch);
				for(int x=0;x<kAtlasW;++x) {
					const DWORD p=src[(size_t)y*kAtlasW+x];
					DWORD a=(p>>16)&255, ag=(p>>8)&255, ab=p&255;
					if(ag>a)a=ag; if(ab>a)a=ab;
					dst[x]=(a<<24)|0x00FFFFFF;
				}
			}
			g_atlas->UnlockRect(0);
		} else ok=false;
	}
	if(oldFont) SelectObject(dc,oldFont);
	if(font) DeleteObject(font);
	if(oldBitmap) SelectObject(dc,oldBitmap);
	DeleteObject(bitmap); DeleteDC(dc);
	if(!ok && g_atlas) { g_atlas->Release(); g_atlas=NULL; }
	return ok;
}

void AddQuad(float x0,float y0,float x1,float y1,float u0,float v0,float u1,float v1,DWORD color)
{
	x0-=0.5f; y0-=0.5f; x1-=0.5f; y1-=0.5f;
	g_vertices.push_back({x0,y0,0,1,color,u0,v0}); g_vertices.push_back({x1,y0,0,1,color,u1,v0}); g_vertices.push_back({x1,y1,0,1,color,u1,v1});
	g_vertices.push_back({x0,y0,0,1,color,u0,v0}); g_vertices.push_back({x1,y1,0,1,color,u1,v1}); g_vertices.push_back({x0,y1,0,1,color,u0,v1});
}
void AddRect(float x,float y,float w,float h,DWORD color)
{
	const float u=((kSolid%kCols)*kCell+kCell*.5f)/kAtlasW, v=((kSolid/kCols)*kCell+kCell*.5f)/kAtlasH;
	AddQuad(x,y,x+w,y+h,u,v,u,v,color);
}
void AddCircle(float cx,float cy,float radius,DWORD color)
{
	const float u=((kSolid%kCols)*kCell+kCell*.5f)/kAtlasW, v=((kSolid/kCols)*kCell+kCell*.5f)/kAtlasH;
	const int segments=20;
	for(int i=0;i<segments;++i) {
		const float a0=(float)i*6.28318530718f/segments, a1=(float)(i+1)*6.28318530718f/segments;
		g_vertices.push_back({cx,cy,0,1,color,u,v});
		g_vertices.push_back({cx+cosf(a0)*radius,cy+sinf(a0)*radius,0,1,color,u,v});
		g_vertices.push_back({cx+cosf(a1)*radius,cy+sinf(a1)*radius,0,1,color,u,v});
	}
}
void AddText(float x,float y,float maxWidth,DWORD color,const char *text,float px=20.0f)
{
	if(!text) return;
	const float scale=px/22.0f, glyph=26.0f*scale;
	float cx=x;
	for(const unsigned char *p=(const unsigned char*)text; *p; ++p) {
		unsigned ch=*p;
		if(ch=='\n') break;
		if(ch<32 || ch>126) ch='?';
		const float advance=(ch==' ')?g_advance[' ']*scale:g_advance[ch]*scale;
		if(cx+advance>x+maxWidth) break;
		if(ch!=' ') {
			const float u0=((float)((ch%kCols)*kCell)+1.0f)/kAtlasW, v0=((float)((ch/kCols)*kCell)+1.0f)/kAtlasH;
			const float u1=((float)((ch%kCols+1)*kCell)-1.0f)/kAtlasW, v1=((float)((ch/kCols+1)*kCell)-1.0f)/kAtlasH;
			AddQuad(cx-2*scale,y-2*scale,cx-2*scale+glyph,y-2*scale+glyph,u0,v0,u1,v1,color);
		}
		cx+=advance;
	}
}
void ChangeValue(bool duration,int delta)
{
	MislMotionSettings s; MislMotionGetSettings(&s);
	if(!duration) MislMotionSetPhaseSpeed(g_group,g_phase,s.speed[g_group][g_phase]+delta*0.05f);
	else { MislMotionClipRange r=s.clipRange[g_group][g_phase]; float first=r.startPercent,last=r.endPercent; if(g_editFocus==2) last+=delta; else first+=delta; MislMotionSetClipRange(g_group,g_phase,true,first,last); }
}
void AdjustPhysicsRow(int row, int delta)
{
	MislMotionSettings s; MislMotionGetSettings(&s);
	if(row==0) MislMotionSetMotionMatching(!s.motionMatchingEnabled);
	else if(row==1) MislMotionSetSpeedMatching(!s.speedMatchingEnabled);
	else if(row==2) MislMotionSetBlendHalfLife(s.blendHalfLife + delta * 0.01f);
	else if(row==3) MislMotionSetLeanStrength(s.leanStrength + delta * 0.10f);
	else if(row==4) MislMotionSetSlopeStrength(s.slopeStrength + delta * 0.10f);
	else if(row==5) MislMotionSetTurnSpeed(s.turnDegreesPerSecond + delta * 15.0f);
}
void SetTrimHandleFromX(int mx)
{
	if(g_trimDragging<0) return;
	const float x0=(float)g_panelX+125.0f, width=(float)g_panelW-170.0f;
	float percent=((float)mx-x0)/width*100.0f; if(percent<0)percent=0; if(percent>100)percent=100;
	MislMotionSettings s; MislMotionGetSettings(&s); MislMotionClipRange r=s.clipRange[g_group][g_phase];
	if(g_trimDragging==0) r.startPercent=percent; else r.endPercent=percent;
	MislMotionSetClipRange(g_group,g_phase,true,r.startPercent,r.endPercent);
}
void ChangeSmooth(int delta)
{
	MislMotionSettings s; MislMotionGetSettings(&s);
	MislMotionSetDirectionSmooth(s.directionSmooth+delta*0.025f);
}
void PollMenuKeyboard()
{
	const int keys[]={VK_ESCAPE,VK_TAB,VK_UP,VK_DOWN,VK_LEFT,VK_RIGHT,VK_PRIOR,VK_NEXT,VK_RETURN,VK_SPACE,VK_F5,'W','A','S','D','E','1','2','3','4'};
	UiLock lock;
	if(!KhaosMenuOpen()) { for(unsigned i=0;i<sizeof(keys)/sizeof(keys[0]);++i) g_polledKeys[keys[i]]=0; return; }
	for(unsigned i=0;i<sizeof(keys)/sizeof(keys[0]);++i) {
		const int key=keys[i]; const bool down=(GetAsyncKeyState(key)&0x8000)!=0;
		if(down && !g_polledKeys[key]) {
			if(key==VK_ESCAPE) { InterlockedExchange(&g_open,0); g_mouseCapturedByUi=false; g_dragging=false; g_resizing=false; g_trimDragging=-1; g_savedFlash=false; _MESSAGE("KHA-OS menu: closed by polled Escape"); }
			else if(key==VK_F5) { MislMotionSaveSettings(); g_savedFlash=true; }
			else if(key==VK_TAB) { if(g_tab==0) g_editFocus=(g_editFocus+1)%4; else g_tab=0; }
			else if(g_tab==1) {
				if(key==VK_UP||key=='W') g_physRow=(g_physRow+5)%6;
				else if(key==VK_DOWN||key=='S') g_physRow=(g_physRow+1)%6;
				else if(key==VK_LEFT||key=='A') AdjustPhysicsRow(g_physRow,-1);
				else if(key==VK_RIGHT||key=='D'||key==VK_RETURN||key==VK_SPACE) AdjustPhysicsRow(g_physRow,1);
			} else {
				if(key=='1'||key=='2'||key=='3'||key=='4') g_group=key-'1';
				else if(key=='E') { MislMotionSettings s; MislMotionGetSettings(&s); MislMotionSetGroupEnabled(g_group,!s.enabled[g_group]); }
				else if(key==VK_PRIOR) g_group=(g_group+kMislGroupCount-1)%kMislGroupCount;
				else if(key==VK_NEXT) g_group=(g_group+1)%kMislGroupCount;
				else if(key==VK_UP||key=='W') g_phase=(g_phase+kMislPhaseCount-1)%kMislPhaseCount;
				else if(key==VK_DOWN||key=='S') g_phase=(g_phase+1)%kMislPhaseCount;
				else if(key==VK_LEFT||key=='A'||key==VK_RIGHT||key=='D') {
					const int delta=(key==VK_LEFT||key=='A')?-1:1;
					if(g_editFocus==0) ChangeValue(false,delta); else if(g_editFocus==1||g_editFocus==2) ChangeValue(true,delta); else ChangeSmooth(delta);
				}
				else if(key==VK_RETURN||key==VK_SPACE) { MislMotionSettings s; MislMotionGetSettings(&s); MislMotionClipRange r=s.clipRange[g_group][g_phase]; MislMotionSetClipRange(g_group,g_phase,!r.enabled,r.startPercent,r.endPercent); }
			}
		}
		g_polledKeys[key]=down?1:0;
	}
}
void SetRenderStates(IDirect3DDevice9 *d,int width,int height)
{
	d->SetVertexShader(NULL); d->SetPixelShader(NULL); d->SetFVF(kFvf);
	d->SetTexture(0,g_atlas); d->SetTexture(1,NULL);
	d->SetTextureStageState(0,D3DTSS_COLOROP,D3DTOP_MODULATE); d->SetTextureStageState(0,D3DTSS_COLORARG1,D3DTA_TEXTURE); d->SetTextureStageState(0,D3DTSS_COLORARG2,D3DTA_DIFFUSE);
	d->SetTextureStageState(0,D3DTSS_ALPHAOP,D3DTOP_MODULATE); d->SetTextureStageState(0,D3DTSS_ALPHAARG1,D3DTA_TEXTURE); d->SetTextureStageState(0,D3DTSS_ALPHAARG2,D3DTA_DIFFUSE);
	d->SetTextureStageState(1,D3DTSS_COLOROP,D3DTOP_DISABLE); d->SetTextureStageState(1,D3DTSS_ALPHAOP,D3DTOP_DISABLE);
	d->SetSamplerState(0,D3DSAMP_MINFILTER,D3DTEXF_LINEAR); d->SetSamplerState(0,D3DSAMP_MAGFILTER,D3DTEXF_LINEAR); d->SetSamplerState(0,D3DSAMP_MIPFILTER,D3DTEXF_NONE);
	d->SetSamplerState(0,D3DSAMP_ADDRESSU,D3DTADDRESS_CLAMP); d->SetSamplerState(0,D3DSAMP_ADDRESSV,D3DTADDRESS_CLAMP);
	d->SetRenderState(D3DRS_ZENABLE,FALSE); d->SetRenderState(D3DRS_ZWRITEENABLE,FALSE); d->SetRenderState(D3DRS_CULLMODE,D3DCULL_NONE);
	d->SetRenderState(D3DRS_ALPHABLENDENABLE,TRUE); d->SetRenderState(D3DRS_SEPARATEALPHABLENDENABLE,FALSE); d->SetRenderState(D3DRS_BLENDOP,D3DBLENDOP_ADD);
	d->SetRenderState(D3DRS_SRCBLEND,D3DBLEND_SRCALPHA); d->SetRenderState(D3DRS_DESTBLEND,D3DBLEND_INVSRCALPHA);
	d->SetRenderState(D3DRS_ALPHATESTENABLE,FALSE); d->SetRenderState(D3DRS_STENCILENABLE,FALSE); d->SetRenderState(D3DRS_COLORWRITEENABLE,0xF);
	d->SetRenderState(D3DRS_SCISSORTESTENABLE,FALSE); d->SetRenderState(D3DRS_LIGHTING,FALSE); d->SetRenderState(D3DRS_FOGENABLE,FALSE);
	d->SetRenderState(D3DRS_SPECULARENABLE,FALSE); d->SetRenderState(D3DRS_FILLMODE,D3DFILL_SOLID); d->SetRenderState(D3DRS_SHADEMODE,D3DSHADE_GOURAUD);
	d->SetRenderState(D3DRS_SRGBWRITEENABLE,FALSE);
	D3DVIEWPORT9 vp={0,0,(DWORD)width,(DWORD)height,0.0f,1.0f}; d->SetViewport(&vp);
}
}

void KhaosMenuToggle()
{
	UiLock lock;
	LONG old;
	do { old=InterlockedCompareExchange(&g_open,0,0); } while(InterlockedCompareExchange(&g_open,old?0:1,old)!=old);
	if(old) { g_mouseCapturedByUi=false; g_dragging=false; g_resizing=false; g_trimDragging=-1; g_savedFlash=false; }
	_MESSAGE("KHA-OS menu: toggle callback -> %s (hosted=%d)",old?"closed":"opened",InterlockedCompareExchange(&g_hosted,0,0));
}
bool KhaosMenuOpen() { return InterlockedCompareExchange(&g_open,0,0)!=0; }

extern "C" __declspec(dllexport) bool KHAOS_Query(KHAOS_PluginInfo *info)
{
	if(!info || info->structSize<sizeof(KHAOS_PluginInfo) || info->apiVersion<1) return false;
	EnsureMonitorWindow();
	info->apiVersion=2; info->structSize=sizeof(KHAOS_PluginInfo); info->flags=0;
	info->pluginId="mislmotion.le"; info->displayName="MISL Motion LE"; info->category="Animation";
	info->dllName="MISLMotionLE.dll"; info->originalHotkey="None"; info->description="Motion Matching & physics ground locomotion for MISL";
	if(!g_queryLogged) { _MESSAGE("KHA-OS API: query accepted (api=%u, struct=%u, plugin=%s)",info->apiVersion,info->structSize,info->pluginId); g_queryLogged=true; }
	return true;
}
extern "C" __declspec(dllexport) void KHAOS_SetHosted(bool hosted)
{
	UiLock lock;
	const LONG oldHosted=InterlockedExchange(&g_hosted,hosted?1:0);
	if(oldHosted!=(hosted?1:0)) _MESSAGE("KHA-OS API: host %s",hosted?"attached":"detached");
	if(!hosted) {
		if(InterlockedExchange(&g_open,0)) _MESSAGE("KHA-OS menu: closed by host detach");
		g_mouseCapturedByUi=false; g_dragging=false; g_resizing=false; g_trimDragging=-1;
	}
}
extern "C" __declspec(dllexport) void KHAOS_ToggleMenu() { KhaosMenuToggle(); }
extern "C" __declspec(dllexport) bool KHAOS_IsMenuOpen() { return KhaosMenuOpen(); }
extern "C" __declspec(dllexport) void KHAOS_RenderFrame(void *hwnd,void *device,int width,int height)
{
	const bool isOpen=KhaosMenuOpen();
	if(isOpen) PollMenuKeyboard();
	if(!g_callbackLogged) {
		_MESSAGE("KHA-OS API: first RenderFrame callback (open=%d hosted=%d hwnd=%p device=%p size=%dx%d)",isOpen?1:0,InterlockedCompareExchange(&g_hosted,0,0),hwnd,device,width,height);
		g_callbackLogged=true;
	}
	if(!isOpen) return;
	if(!g_openFrameLogged) { _MESSAGE("KHA-OS API: first open RenderFrame (hosted=%d hwnd=%p device=%p size=%dx%d)",InterlockedCompareExchange(&g_hosted,0,0),hwnd,device,width,height); g_openFrameLogged=true; }
	if(!device) { if(!g_noDeviceLogged) { _MESSAGE("KHA-OS menu: open but host supplied a null Direct3D device"); g_noDeviceLogged=true; } return; }
	if(width<600 || height<460) { if(!g_smallViewportLogged) { _MESSAGE("KHA-OS: viewport too small for the requested window (%dx%d)",width,height); g_smallViewportLogged=true; } return; }
	UiLock lock;
	if(!KhaosMenuOpen()) return;
	IDirect3DDevice9 *d=(IDirect3DDevice9*)device;
	if(g_device!=d) { if(g_atlas){g_atlas->Release();g_atlas=NULL;} g_device=d; }
	if(!g_atlas && !BuildAtlas(d)) {
		if(!g_atlasFailedLogged) { _MESSAGE("KHA-OS menu: GDI font atlas creation failed; panel drawing unavailable"); g_atlasFailedLogged=true; }
		return;
	}
	if(!g_atlasBuiltLogged) { _MESSAGE("KHA-OS menu: font atlas built"); g_atlasBuiltLogged=true; }
	IDirect3DStateBlock9 *state=NULL;
	const HRESULT stateResult=d->CreateStateBlock(D3DSBT_ALL,&state);
	if(FAILED(stateResult) || !state) {
		if(!g_drawFailedLogged) { _MESSAGE("KHA-OS menu: state capture failed (0x%08X)",(unsigned)stateResult); g_drawFailedLogged=true; }
		return;
	}
	const HRESULT captureResult=state->Capture();
	if(FAILED(captureResult)) {
		if(!g_drawFailedLogged) { _MESSAGE("KHA-OS menu: state capture failed (0x%08X)",(unsigned)captureResult); g_drawFailedLogged=true; }
		state->Release(); return;
	}
	g_width=width; g_height=height; g_vertices.clear(); g_vertices.reserve(6000);
	if(isOpen) {
	if(!g_positioned) { g_panelX=(width-g_panelW)/2; g_panelY=(height-g_panelH)/2; g_positioned=true; }
	if(g_panelW>width)g_panelW=width; if(g_panelH>height)g_panelH=height;
	if(g_panelX+g_panelW>width) g_panelX=width-g_panelW; if(g_panelY+g_panelH>height) g_panelY=height-g_panelH;
	if(g_panelX<0)g_panelX=0; if(g_panelY<0)g_panelY=0;
	const int x=g_panelX, y=g_panelY, pw=g_panelW, ph=g_panelH;
	AddRect((float)x,(float)y,(float)pw,(float)ph,0xF0182029); AddRect((float)x,(float)y,(float)pw,3,0xFFD9BE7F);
	AddText((float)x+22,(float)y+13,(float)pw-230,0xFFD9BE7F,"KHA-OS | MISL MOTION LE",21);
	AddRect((float)(x+pw-40),(float)y+8,30,28,0xFF573A3A); AddText((float)x+pw-33,(float)y+8,24,0xFFFFFFFF,"X",18);
	AddRect((float)(x+pw-174),(float)y+10,128,26,0xFF344657);
	char monitorLabel[32]; _snprintf_s(monitorLabel,sizeof(monitorLabel),_TRUNCATE,"Monitor: %s",InterlockedCompareExchange(&g_monitorOpen,0,0)?"ON":"OFF");
	AddText((float)x+pw-166,(float)y+13,115,0xFFEDE7D6,monitorLabel,14);

	// Tabs at y+46
	AddRect((float)(x+18),(float)(y+46),180,26,g_tab==0?0xFF344657:0xFF232C36);
	AddText((float)x+30,(float)y+50,160,g_tab==0?0xFFD9BE7F:0xFF9AA3AD,"Locomocao & Clips",14);
	AddRect((float)(x+204),(float)(y+46),195,26,g_tab==1?0xFF344657:0xFF232C36);
	AddText((float)x+216,(float)y+50,175,g_tab==1?0xFFD9BE7F:0xFF9AA3AD,"Fisica & Motion Match",14);

	MislMotionSettings s; MislMotionGetSettings(&s);
	AddRect((float)(x+410),(float)(y+46),195,26,0xFF232C36);
	AddText((float)x+420,(float)y+50,180,0xFFD9BE7F,s.baseGaitWalk?"Base gait: Walk":"Base gait: Run",14);

	if(g_tab==0) {
		for(int i=0;i<kMislGroupCount;++i) {
			const int rowY=y+92+i*32;
			AddRect((float)(x+18),(float)rowY,(float)(pw-36),29,i==g_group?0xFF344657:0xFF252E38);
			AddText((float)x+30,(float)rowY+6,450,s.enabled[i]?0xFFEDE7D6:0xFF9AA3AD,g_groups[i],18);
			AddText((float)x+pw-62,(float)rowY+6,48,s.enabled[i]?0xFF8FD18F:0xFFE58A8A,s.enabled[i]?"ON":"OFF",18);
		}
		if(s.enabled[g_group]) {
			const int py=y+226;
			AddText((float)x+24,(float)py,370,0xFF9AA3AD,"CLIP MISL (ativo / direcao F)",13);
			AddText((float)x+430,(float)py,170,0xFF9AA3AD,"VELOCIDADE",14);
			for(int p=0;p<kMislPhaseCount;++p) {
				const int rowY=py+23+p*29;
				if(p==g_phase) AddRect((float)(x+18),(float)rowY,(float)(pw-36),27,0xFF344657);
				char clipName[160]={0}; MislMotionGetClipName(g_group,p,clipName,sizeof(clipName));
				AddText((float)x+26,(float)rowY+6,390,0xFFEDE7D6,clipName,12);
				char value[64]; _snprintf_s(value,sizeof(value),_TRUNCATE,"- %.2fx +",s.speed[g_group][p]);
				AddText((float)x+430,(float)rowY+4,145,g_editFocus==0&&p==g_phase?0xFFD9BE7F:0xFFEDE7D6,value,16);
			}
			const MislMotionClipRange & selected=s.clipRange[g_group][g_phase];
			const float trackX=(float)x+125.0f, trackW=(float)pw-170.0f, trackY=(float)y+414.0f;
			const float left=trackX+trackW*selected.startPercent/100.0f, right=trackX+trackW*selected.endPercent/100.0f;
			AddText((float)x+24,(float)y+385,400,0xFFD9BE7F,"Recorte comum a todas as direcoes",16);
			AddRect(trackX,trackY-2,trackW,5,0xFF555B63);
			AddRect(left,trackY-3,right-left,7,selected.enabled?0xFFD99CE5:0xFF89919A);
			AddCircle(left,trackY,12,0xFF222830); AddCircle(left,trackY,8,0xFFD99CE5);
			AddCircle(right,trackY,12,0xFF222830); AddCircle(right,trackY,8,0xFFD99CE5);
			char trimText[128]; _snprintf_s(trimText,sizeof(trimText),_TRUNCATE,"Trim %s     Inicio %d%%                         Fim %d%%",selected.enabled?"ON":"OFF",(int)selected.startPercent,(int)selected.endPercent);
			AddText((float)x+24,(float)y+438,(float)pw-48,0xFFEDE7D6,trimText,15);
			AddText((float)x+24,(float)y+462,(float)pw-48,0xFF9AA3AD,"Editar o intervalo ativa Trim; a velocidade do clip mantem-se.",13);
			if(g_editFocus==1 || g_editFocus==2) AddRect((float)(g_editFocus==1?left-2:right-2),trackY-13,4,26,0xFFFFFFFF);
		}
		char smooth[96]; _snprintf_s(smooth,sizeof(smooth),_TRUNCATE,"Smooth direcional:  -  %.3fs  +",s.directionSmooth);
		AddText((float)x+24,(float)y+488,550,g_editFocus==3?0xFFD9BE7F:0xFF9AA3AD,smooth,16);
	} else {
		const char * labels[6] = {
			"Motion Matching (busca 10 Hz por FEAT)",
			"Speed Matching (ajusta ciclo a velocidade real)",
			"Inertialization Half-Life (suavizacao de transicao)",
			"Body Lean Strength (inclinacao aceleracao/curva)",
			"Slope Adaptation (subida / descida)",
			"Body Turn Speed (velocidade de rotacao do corpo)"
		};
		char vals[6][48];
		_snprintf_s(vals[0],sizeof(vals[0]),_TRUNCATE,"%s", s.motionMatchingEnabled?"ON":"OFF");
		_snprintf_s(vals[1],sizeof(vals[1]),_TRUNCATE,"%s", s.speedMatchingEnabled?"ON":"OFF");
		_snprintf_s(vals[2],sizeof(vals[2]),_TRUNCATE,"- %.2fs +", s.blendHalfLife);
		_snprintf_s(vals[3],sizeof(vals[3]),_TRUNCATE,"- %.2fx +", s.leanStrength);
		_snprintf_s(vals[4],sizeof(vals[4]),_TRUNCATE,"- %.2fx +", s.slopeStrength);
		_snprintf_s(vals[5],sizeof(vals[5]),_TRUNCATE,"- %.0f deg/s +", s.turnDegreesPerSecond);

		for(int r=0; r<6; ++r) {
			const int rowY=y+92+r*38;
			AddRect((float)(x+18),(float)rowY,(float)(pw-36),32,r==g_physRow?0xFF344657:0xFF252E38);
			AddText((float)x+30,(float)rowY+7,420,0xFFEDE7D6,labels[r],15);
			DWORD vc = (r<=1) ? ((r==0?s.motionMatchingEnabled:s.speedMatchingEnabled)?0xFF8FD18F:0xFFE58A8A) : 0xFFD9BE7F;
			AddText((float)x+pw-170,(float)rowY+7,145,vc,vals[r],15);
		}

		MislMotionTelemetry t; MislMotionGetTelemetry(&t);
		AddRect((float)(x+18),(float)(y+340),(float)(pw-36),140,0xFF1F2730);
		AddText((float)x+30,(float)(y+348),300,0xFFD9BE7F,"TELEMETRIA EM TEMPO REAL",15);
		char tl1[128], tl2[128], tl3[128];
		_snprintf_s(tl1,sizeof(tl1),_TRUNCATE,"Clip: %s (%s / %s)", t.active?t.clipId:"-", t.gaitName, t.terrainName);
		_snprintf_s(tl2,sizeof(tl2),_TRUNCATE,"Vel: %.1f u/s  |  Rate: %.2fx  |  Slope: %+.1f deg", t.speedXY, t.playbackRate, t.slopeDegrees);
		_snprintf_s(tl3,sizeof(tl3),_TRUNCATE,"Lean Pitch: %+.1f deg  Roll: %+.1f deg  |  YawOff: %+.1f deg  |  MM: %.2f (%.2fms)",
			t.leanPitchDeg, t.leanRollDeg, t.bodyYawOffsetDeg, t.matchScore, t.queryMs);
		AddText((float)x+30,(float)(y+378),(float)pw-60,0xFFEDE7D6,tl1,14);
		AddText((float)x+30,(float)(y+406),(float)pw-60,0xFFA5C6E0,tl2,14);
		AddText((float)x+30,(float)(y+434),(float)pw-60,0xFF9AA3AD,tl3,13);
	}

	AddText((float)x+24,(float)y+514,(float)pw-210,0xFF9AA3AD,"W/S linha  A/D editar  F5 guardar  Esc fechar",14);
	AddRect((float)(x+pw-170),(float)(y+ph-39),92,27,0xFF31513D); AddText((float)x+pw-157,(float)(y+ph-36),75,0xFFFFFFFF,g_savedFlash?"Guardado":"Guardar",15);
	AddRect((float)(x+pw-30),(float)(y+ph-30),28,28,0xFF344657);
	AddRect((float)(x+pw-16),(float)(y+ph-24),2,14,0xFFD9BE7F);
	AddRect((float)(x+pw-23),(float)(y+ph-17),14,2,0xFFD9BE7F);
	}
	const HRESULT beginResult=d->BeginScene();
	const bool began=SUCCEEDED(beginResult);
	if(!began && !g_beginSceneLogged) { _MESSAGE("KHA-OS menu: BeginScene returned 0x%08X; drawing inside host scene",(unsigned)beginResult); g_beginSceneLogged=true; }
	SetRenderStates(d,width,height);
	if(!g_vertices.empty()) {
		const HRESULT drawResult=d->DrawPrimitiveUP(D3DPT_TRIANGLELIST,(UINT)(g_vertices.size()/3),g_vertices.data(),sizeof(Vertex));
		if(FAILED(drawResult)) {
			if(!g_drawFailedLogged) { _MESSAGE("KHA-OS menu: Direct3D draw failed (0x%08X)",(unsigned)drawResult); g_drawFailedLogged=true; }
		} else {
			if(!g_renderLogged) { _MESSAGE("KHA-OS menu: first frame drawn at %dx%d",width,height); g_renderLogged=true; }
		}
	}
	if(began) d->EndScene();
	const HRESULT restoreResult=state->Apply();
	if(FAILED(restoreResult) && !g_drawFailedLogged) { _MESSAGE("KHA-OS menu: Direct3D state restore failed (0x%08X)",(unsigned)restoreResult); g_drawFailedLogged=true; }
	state->Release();
}
extern "C" __declspec(dllexport) bool KHAOS_ProcessWndProc(void *hwnd,unsigned int msg,uintptr_t wp,intptr_t lp)
{
	if(!KhaosMenuOpen() && !g_mouseCapturedByUi) return false;
	UiLock lock;
	const bool menuOpen=KhaosMenuOpen();
	if(menuOpen && (msg==WM_KEYDOWN || msg==WM_SYSKEYDOWN)) {
		if(!g_keyRouteLogged) { _MESSAGE("KHA-OS input: keyboard message received by plugin WndProc"); g_keyRouteLogged=true; }
		if(wp==VK_ESCAPE||wp==VK_TAB||wp==VK_UP||wp==VK_DOWN||wp==VK_LEFT||wp==VK_RIGHT||wp==VK_PRIOR||wp==VK_NEXT||wp==VK_RETURN||wp==VK_SPACE||wp==VK_F5||
			(wp>='1'&&wp<='4')||wp=='W'||wp=='A'||wp=='S'||wp=='D'||wp=='E') return true;
		return false;
	}
	if(menuOpen && (msg==WM_KEYUP || msg==WM_SYSKEYUP)) {
		if((wp>='1' && wp<='4') || wp=='E' || wp=='W' || wp=='A' || wp=='S' || wp=='D' ||
			wp==VK_ESCAPE || wp==VK_F5 || wp==VK_TAB || wp==VK_PRIOR || wp==VK_NEXT ||
			wp==VK_UP || wp==VK_DOWN || wp==VK_LEFT || wp==VK_RIGHT || wp==VK_RETURN || wp==VK_SPACE) return true;
		return false;
	}
	if(msg==WM_LBUTTONUP) { const bool hadUiClick=g_mouseCapturedByUi, hadDrag=g_dragging||g_resizing||g_trimDragging>=0; g_mouseCapturedByUi=false; g_dragging=false; g_resizing=false; g_trimDragging=-1; g_savedFlash=false; return menuOpen||hadUiClick||hadDrag; }
	if(msg<WM_MOUSEFIRST || msg>WM_MOUSELAST) return false;
	if(msg!=WM_LBUTTONDOWN && msg!=WM_MOUSEMOVE) return menuOpen;
	if(msg==WM_LBUTTONDOWN && menuOpen) g_mouseCapturedByUi=true;
	int mx=(int)(int16_t)(lp&0xFFFF), my=(int)(int16_t)((lp>>16)&0xFFFF);
	RECT rc; if(hwnd && GetClientRect((HWND)hwnd,&rc) && rc.right>0 && rc.bottom>0 && g_width>0) { mx=(int)(mx*(float)g_width/rc.right); my=(int)(my*(float)g_height/rc.bottom); }
	if(msg==WM_MOUSEMOVE) {
		if(g_trimDragging>=0 && (wp&MK_LBUTTON)) SetTrimHandleFromX(mx);
		else if(g_dragging && (wp&MK_LBUTTON)) { g_panelX=mx-g_dragDX; g_panelY=my-g_dragDY; if(g_panelX<0)g_panelX=0; if(g_panelY<0)g_panelY=0; if(g_panelX+g_panelW>g_width)g_panelX=g_width-g_panelW; if(g_panelY+g_panelH>g_height)g_panelY=g_height-g_panelH; }
		else if(g_resizing && (wp&MK_LBUTTON)) { g_panelW=mx-g_panelX; g_panelH=my-g_panelY; if(g_panelW<600)g_panelW=600; if(g_panelH<540)g_panelH=540; if(g_panelX+g_panelW>g_width)g_panelW=g_width-g_panelX; if(g_panelY+g_panelH>g_height)g_panelH=g_height-g_panelY; }
		else { g_dragging=false; g_resizing=false; }
		return menuOpen;
	}
	if(!menuOpen) return false;
	const int x=g_panelX,y=g_panelY,pw=g_panelW,ph=g_panelH;
	if(mx<x || mx>x+pw || my<y || my>y+ph) return true;

	// Title bar & Monitor button
	if(my<y+42) {
		if(mx>=x+pw-44) { InterlockedExchange(&g_open,0); g_mouseCapturedByUi=false; g_dragging=false; g_resizing=false; g_trimDragging=-1; g_savedFlash=false; _MESSAGE("KHA-OS menu: closed by window button"); return true; }
		if(mx>=x+pw-180 && mx<=x+pw-44) { const bool next=!InterlockedCompareExchange(&g_monitorOpen,0,0); SetMonitorOpen(next); _MESSAGE("MISL independent monitor: %s",next?"opened":"closed"); return true; }
		g_dragging=true; g_resizing=false; g_dragDX=mx-x; g_dragDY=my-y; return true;
	}

	// Tabs & Base Gait toggle at y+46..y+72
	if(my>=y+44 && my<=y+74) {
		if(mx>=x+18 && mx<=x+198) { g_tab=0; return true; }
		if(mx>=x+204 && mx<=x+399) { g_tab=1; return true; }
		if(mx>=x+410 && mx<=x+605) { MislMotionSettings s; MislMotionGetSettings(&s); MislMotionSetBaseGaitWalk(!s.baseGaitWalk); return true; }
		return true;
	}

	// Resize & Save buttons
	if(mx>=x+pw-32 && my>=y+ph-32) { g_resizing=true; g_dragging=false; return true; }
	if(mx>=x+pw-180 && mx<=x+pw-70 && my>=y+ph-44 && my<=y+ph-8) { MislMotionSaveSettings(); g_savedFlash=true; _MESSAGE("KHA-OS menu: settings saved"); return true; }

	if(g_tab==1) {
		if(my>=y+92 && my<y+92+6*38) {
			const int row=(my-(y+92))/38;
			g_physRow=row;
			if(row<=1) AdjustPhysicsRow(row,1);
			else if(mx>=x+pw-180) AdjustPhysicsRow(row, mx < x+pw-95 ? -1 : 1);
			return true;
		}
		return true;
	}

	// Tab 0: Group rows (drawn at y+92 + i*32)
	if(my>=y+92 && my<y+92+kMislGroupCount*32) {
		const int row=(my-(y+92))/32;
		if(mx>x+pw-90) { MislMotionSettings s; MislMotionGetSettings(&s); MislMotionSetGroupEnabled(row,!s.enabled[row]); }
		else g_group=row;
		return true;
	}
	// Phase rows (drawn at py=y+226, rowY=py+23+p*29; speed at x+430..x+575)
	const int py=y+226;
	if(my>=py+23 && my<py+23+kMislPhaseCount*29) {
		g_phase=(my-(py+23))/29;
		if(mx>=x+420 && mx<x+585) { g_editFocus=0; ChangeValue(false, mx<x+500?-1:1); }
		return true;
	}
	if(my>=y+400 && my<=y+428 && mx>=x+125 && mx<x+pw-45) {
		MislMotionSettings s; MislMotionGetSettings(&s); MislMotionClipRange r=s.clipRange[g_group][g_phase];
		const float left=(float)(x+125)+(float)(pw-170)*r.startPercent/100.0f, right=(float)(x+125)+(float)(pw-170)*r.endPercent/100.0f;
		g_trimDragging=fabsf((float)mx-left)<=fabsf((float)mx-right)?0:1; g_editFocus=g_trimDragging+1; SetTrimHandleFromX(mx); return true;
	}
	if(my>=y+432 && my<=y+458) { MislMotionSettings s; MislMotionGetSettings(&s); MislMotionClipRange r=s.clipRange[g_group][g_phase]; MislMotionSetClipRange(g_group,g_phase,!r.enabled,r.startPercent,r.endPercent); return true; }
	if(my>=y+488 && my<=y+512) { g_editFocus=3; MislMotionSettings s; MislMotionGetSettings(&s); MislMotionSetDirectionSmooth(s.directionSmooth+(mx<x+300?-0.025f:0.025f)); return true; }
	return true;
}
