#include "KhaosMenu.h"
#include "MislMotion.h"
#include "Log.h"
#include <windows.h>
#include <d3d9.h>
#include <stdint.h>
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
int g_group = kMislRun, g_phase = kMislLoop, g_direction = 0;
volatile LONG g_uiLock = 0;
int g_width = 0, g_height = 0;
int g_panelX = 0, g_panelY = 0, g_panelW = 700, g_panelH = 560;
int g_dragDX = 0, g_dragDY = 0;
bool g_positioned = false, g_dragging = false, g_resizing = false, g_savedFlash = false;
int g_monitorX = 24, g_monitorY = 24, g_monitorDX = 0, g_monitorDY = 0;
bool g_monitorDragging = false;
bool g_mouseCapturedByUi = false;
IDirect3DDevice9 *g_device = NULL;
IDirect3DTexture9 *g_atlas = NULL;
float g_advance[128] = {};
std::vector<Vertex> g_vertices;
bool g_atlasFailedLogged = false, g_renderLogged = false, g_drawFailedLogged = false;
bool g_queryLogged = false, g_callbackLogged = false, g_openFrameLogged = false, g_noDeviceLogged = false, g_smallViewportLogged = false;
bool g_atlasBuiltLogged = false, g_beginSceneLogged = false;
bool g_monitorOnlyFrameLogged = false;
const char *g_groups[] = { "Parado / viradas", "Walk (base opcional)", "Run (trote / WASD)", "Sprint (Shift + WASD)" };
const char *g_phases[] = { "Inicio", "Ciclo", "Paragem", "Transicao" };
const char *g_dirs[] = { "F", "FL", "FR", "B", "BL", "BR", "L", "R" };

// Keep compatibility with the older Windows SDK shipped in the Skyrim LE build chain.
struct UiLock { UiLock() { while(InterlockedExchange(&g_uiLock,1)) Sleep(0); } ~UiLock() { InterlockedExchange(&g_uiLock,0); } };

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
	else { MislMotionClipRange r=s.clipRange[g_group][g_phase][g_direction]; float first=r.startPercent,last=r.endPercent; if(GetAsyncKeyState(VK_CONTROL)&0x8000) last+=delta; else first+=delta; MislMotionSetClipRange(g_group,g_phase,g_direction,r.enabled,first,last); }
}
void ChangeSmooth(int delta)
{
	MislMotionSettings s; MislMotionGetSettings(&s);
	MislMotionSetDirectionSmooth(s.directionSmooth+delta*0.025f);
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
	_MESSAGE("KHA-OS menu: toggle callback -> %s (hosted=%d)",old?"closed":"opened",InterlockedCompareExchange(&g_hosted,0,0));
}
bool KhaosMenuOpen() { return InterlockedCompareExchange(&g_open,0,0)!=0; }

extern "C" __declspec(dllexport) bool KHAOS_Query(KHAOS_PluginInfo *info)
{
	if(!info || info->structSize<sizeof(KHAOS_PluginInfo) || info->apiVersion<1) return false;
	info->apiVersion=2; info->structSize=sizeof(KHAOS_PluginInfo); info->flags=0;
	info->pluginId="mislmotion.le"; info->displayName="MISL Motion LE"; info->category="Animation";
	info->dllName="MISLMotionLE.dll"; info->originalHotkey="None"; info->description="Ground locomotion tuning for MISL animations";
	if(!g_queryLogged) { _MESSAGE("KHA-OS API: query accepted (api=%u, struct=%u, plugin=%s)",info->apiVersion,info->structSize,info->pluginId); g_queryLogged=true; }
	return true;
}
extern "C" __declspec(dllexport) void KHAOS_SetHosted(bool hosted)
{
	const LONG oldHosted=InterlockedExchange(&g_hosted,hosted?1:0);
	if(oldHosted!=(hosted?1:0)) _MESSAGE("KHA-OS API: host %s",hosted?"attached":"detached");
	if(!hosted && InterlockedExchange(&g_open,0)) _MESSAGE("KHA-OS menu: closed by host detach");
}
extern "C" __declspec(dllexport) void KHAOS_ToggleMenu() { KhaosMenuToggle(); }
extern "C" __declspec(dllexport) bool KHAOS_IsMenuOpen() { return KhaosMenuOpen(); }
extern "C" __declspec(dllexport) void KHAOS_RenderFrame(void *hwnd,void *device,int width,int height)
{
	const bool isOpen=KhaosMenuOpen();
	const bool monitorOpen=InterlockedCompareExchange(&g_monitorOpen,0,0)!=0;
	if(!g_callbackLogged) {
		_MESSAGE("KHA-OS API: first RenderFrame callback (open=%d hosted=%d hwnd=%p device=%p size=%dx%d)",isOpen?1:0,InterlockedCompareExchange(&g_hosted,0,0),hwnd,device,width,height);
		g_callbackLogged=true;
	}
	if(!isOpen && !monitorOpen) return;
	if(!g_openFrameLogged) { _MESSAGE("KHA-OS API: first open RenderFrame (hosted=%d hwnd=%p device=%p size=%dx%d)",InterlockedCompareExchange(&g_hosted,0,0),hwnd,device,width,height); g_openFrameLogged=true; }
	if(!device) { if(!g_noDeviceLogged) { _MESSAGE("KHA-OS menu: open but host supplied a null Direct3D device"); g_noDeviceLogged=true; } return; }
	if((isOpen && (width<600 || height<460)) || (!isOpen && monitorOpen && (width<420 || height<90))) { if(!g_smallViewportLogged) { _MESSAGE("KHA-OS: viewport too small for the requested window (%dx%d)",width,height); g_smallViewportLogged=true; } return; }
	UiLock lock;
	if(!KhaosMenuOpen() && !InterlockedCompareExchange(&g_monitorOpen,0,0)) return;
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
	g_width=width; g_height=height; g_vertices.clear(); g_vertices.reserve(5000);
	if(isOpen) {
	if(!g_positioned) { g_panelX=(width-g_panelW)/2; g_panelY=(height-g_panelH)/2; g_positioned=true; }
	if(g_panelW>width)g_panelW=width; if(g_panelH>height)g_panelH=height;
	if(g_panelX+g_panelW>width) g_panelX=width-g_panelW; if(g_panelY+g_panelH>height) g_panelY=height-g_panelH;
	if(g_panelX<0)g_panelX=0; if(g_panelY<0)g_panelY=0;
	const int x=g_panelX, y=g_panelY, pw=g_panelW, ph=g_panelH;
	AddRect((float)x,(float)y,(float)pw,(float)ph,0xF0182029); AddRect((float)x,(float)y,(float)pw,3,0xFFD9BE7F);
	AddText((float)x+22,(float)y+13,(float)pw-80,0xFFD9BE7F,"KHA-OS | MISL MOTION LE",21);
	AddRect((float)(x+pw-40),(float)y+8,30,28,0xFF573A3A); AddText((float)x+pw-33,(float)y+8,24,0xFFFFFFFF,"X",18);
	AddText((float)x+22,(float)y+39,(float)pw-205,0xFFEDE7D6,"WASD: Run (trote); Shift: Sprint.",16);
	AddRect((float)(x+pw-174),(float)y+31,128,24,0xFF344657);
	char monitorLabel[32]; _snprintf_s(monitorLabel,sizeof(monitorLabel),_TRUNCATE,"Monitor: %s",monitorOpen?"ON":"OFF");
	AddText((float)x+pw-166,(float)y+33,115,0xFFEDE7D6,monitorLabel,14);
	MislMotionSettings s; MislMotionGetSettings(&s);
	AddText((float)x+22,(float)y+58,220,0xFFD9BE7F,s.baseGaitWalk?"Base gait: Walk":"Base gait: Run",15);
	for(int i=0;i<kMislGroupCount;++i) {
		const int rowY=y+76+i*38;
		AddRect((float)(x+18),(float)rowY,(float)(pw-36),33,i==g_group?0xFF344657:0xFF252E38);
		AddText((float)x+30,(float)rowY+6,450,s.enabled[i]?0xFFEDE7D6:0xFF9AA3AD,g_groups[i],18);
		AddText((float)x+pw-62,(float)rowY+6,48,s.enabled[i]?0xFF8FD18F:0xFFE58A8A,s.enabled[i]?"ON":"OFF",18);
	}
	if(s.enabled[g_group]) {
		const int py=y+234;
		AddText((float)x+24,(float)py,160,0xFF9AA3AD,"FASE",15);
		AddText((float)x+205,(float)py,170,0xFF9AA3AD,"VELOCIDADE",15);
		for(int p=0;p<kMislPhaseCount;++p) {
			const int rowY=py+23+p*29;
			if(p==g_phase) AddRect((float)(x+18),(float)rowY,(float)(pw-36),27,0xFF344657);
			AddText((float)x+26,(float)rowY+4,165,0xFFEDE7D6,g_phases[p],17);
			char value[64]; _snprintf_s(value,sizeof(value),_TRUNCATE,"- %.2fx +",s.speed[g_group][p]); AddText((float)x+205,(float)rowY+4,165,0xFFEDE7D6,value,17);
			const MislMotionClipRange & cr=s.clipRange[g_group][p][g_direction];
			_snprintf_s(value,sizeof(value),_TRUNCATE,"Trim %s  %d-%d%%",cr.enabled?"ON":"OFF",(int)cr.startPercent,(int)cr.endPercent);
			AddText((float)x+405,(float)rowY+4,220,0xFFEDE7D6,value,16);
		}
		AddText((float)x+24,(float)y+386,170,0xFFD9BE7F,"Direcao do clip:",15);
		for(int d=0;d<kMislDirectionCount;++d) { int bx=x+205+d*54; AddRect((float)bx,(float)y+380,48,25,d==g_direction?0xFF526A7A:0xFF252E38); AddText((float)bx+8,(float)y+383,40,0xFFEDE7D6,g_dirs[d],14); }
		const MislMotionClipRange & selected=s.clipRange[g_group][g_phase][g_direction];
		char trimText[128]; _snprintf_s(trimText,sizeof(trimText),_TRUNCATE,"Fase selecionada: Trim %s | Inicio %d%% (-/+ setas) | Fim %d%% (Ctrl+setas)",selected.enabled?"ON":"OFF",(int)selected.startPercent,(int)selected.endPercent);
		AddText((float)x+24,(float)y+414,(float)pw-48,0xFFEDE7D6,trimText,15);
		AddText((float)x+24,(float)y+438,(float)pw-48,0xFF9AA3AD,"Clique no valor Trim para ativar/desativar. Setas ajustam; Ctrl+setas ajusta o fim.",14);
	}
	char smooth[96]; _snprintf_s(smooth,sizeof(smooth),_TRUNCATE,"Crossfade de pose na direcao:  -  %.3fs  +",s.directionSmooth);
	AddText((float)x+24,(float)y+462,550,0xFFD9BE7F,smooth,16);
	AddText((float)x+24,(float)y+488,(float)pw-210,0xFF9AA3AD,"Setas: velocidade/recorte. Arraste o topo; ESC fecha.",15);
	AddRect((float)(x+pw-170),(float)(y+ph-39),92,27,0xFF31513D); AddText((float)x+pw-157,(float)(y+ph-36),75,0xFFFFFFFF,g_savedFlash?"Guardado":"Guardar",15);
	AddRect((float)(x+pw-22),(float)(y+ph-22),18,18,0xFF9AA3AD);
	}
	if(monitorOpen) {
		if(g_monitorX+420>width)g_monitorX=width-420; if(g_monitorY+90>height)g_monitorY=height-90;
		if(g_monitorX<0)g_monitorX=0; if(g_monitorY<0)g_monitorY=0;
		const int ox=g_monitorX, oy=g_monitorY;
		AddRect((float)ox,(float)oy,420,90,0xF0182029); AddRect((float)ox,(float)oy,420,26,0xFF344657);
		AddText((float)ox+10,(float)oy+3,360,0xFFD9BE7F,"MISL LIVE MONITOR",15);
		AddRect((float)(ox+388),(float)oy+3,24,20,0xFF573A3A); AddText((float)ox+394,(float)oy+2,16,0xFFFFFFFF,"X",14);
		char runtime[256]={0}; MislMotionGetRuntimeInfo(runtime,sizeof(runtime));
		char * secondLine=strchr(runtime,'\n');
		if(secondLine) { *secondLine++=0; AddText((float)ox+10,(float)oy+34,400,0xFFEDE7D6,runtime,15); AddText((float)ox+10,(float)oy+58,400,0xFF9AA3AD,secondLine,13); }
		else AddText((float)ox+10,(float)oy+38,400,0xFFEDE7D6,runtime,15);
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
			if(!isOpen && monitorOpen && !g_monitorOnlyFrameLogged) { _MESSAGE("KHA-OS live monitor: frame drawn while main KHA-OS panel is closed"); g_monitorOnlyFrameLogged=true; }
		}
	}
	if(began) d->EndScene();
	const HRESULT restoreResult=state->Apply();
	if(FAILED(restoreResult) && !g_drawFailedLogged) { _MESSAGE("KHA-OS menu: Direct3D state restore failed (0x%08X)",(unsigned)restoreResult); g_drawFailedLogged=true; }
	state->Release();
}
extern "C" __declspec(dllexport) bool KHAOS_ProcessWndProc(void *hwnd,unsigned int msg,uintptr_t wp,intptr_t lp)
{
	if(!KhaosMenuOpen() && !InterlockedCompareExchange(&g_monitorOpen,0,0) && !g_mouseCapturedByUi) return false;
	UiLock lock;
	const bool menuOpen=KhaosMenuOpen(), monitorOpen=InterlockedCompareExchange(&g_monitorOpen,0,0)!=0;
	if(msg==WM_KEYDOWN && wp==VK_ESCAPE && menuOpen) { InterlockedExchange(&g_open,0); _MESSAGE("KHA-OS menu: closed by Escape; monitor state preserved"); return true; }
	if(menuOpen && msg==WM_KEYDOWN && (wp==VK_LEFT || wp==VK_RIGHT)) { ChangeValue(false,wp==VK_LEFT?-1:1); return true; }
	if(menuOpen && msg==WM_KEYDOWN && (wp==VK_UP || wp==VK_DOWN)) { ChangeValue(true,wp==VK_UP?1:-1); return true; }
	if(msg==WM_LBUTTONUP) { const bool hadUiClick=g_mouseCapturedByUi, hadDrag=g_dragging||g_resizing||g_monitorDragging; g_mouseCapturedByUi=false; g_dragging=false; g_resizing=false; g_monitorDragging=false; g_savedFlash=false; return menuOpen||hadUiClick||hadDrag; }
	if(msg<WM_MOUSEFIRST || msg>WM_MOUSELAST) return false;
	if(msg!=WM_LBUTTONDOWN && msg!=WM_MOUSEMOVE) return menuOpen;
	if(msg==WM_LBUTTONDOWN && (menuOpen||monitorOpen)) g_mouseCapturedByUi=true;
	int mx=(int)(int16_t)(lp&0xFFFF), my=(int)(int16_t)((lp>>16)&0xFFFF);
	RECT rc; if(hwnd && GetClientRect((HWND)hwnd,&rc) && rc.right>0 && rc.bottom>0 && g_width>0) { mx=(int)(mx*(float)g_width/rc.right); my=(int)(my*(float)g_height/rc.bottom); }
	if(msg==WM_MOUSEMOVE) {
		if(g_monitorDragging && (wp&MK_LBUTTON)) { g_monitorX=mx-g_monitorDX; g_monitorY=my-g_monitorDY; if(g_monitorX<0)g_monitorX=0; if(g_monitorY<0)g_monitorY=0; if(g_monitorX+420>g_width)g_monitorX=g_width-420; if(g_monitorY+90>g_height)g_monitorY=g_height-90; }
		else if(g_dragging && (wp&MK_LBUTTON)) { g_panelX=mx-g_dragDX; g_panelY=my-g_dragDY; if(g_panelX<0)g_panelX=0; if(g_panelY<0)g_panelY=0; if(g_panelX+g_panelW>g_width)g_panelX=g_width-g_panelW; if(g_panelY+g_panelH>g_height)g_panelY=g_height-g_panelH; }
		else if(g_resizing && (wp&MK_LBUTTON)) { g_panelW=mx-g_panelX; g_panelH=my-g_panelY; if(g_panelW<700)g_panelW=700; if(g_panelH<560)g_panelH=560; if(g_panelX+g_panelW>g_width)g_panelW=g_width-g_panelX; if(g_panelY+g_panelH>g_height)g_panelH=g_height-g_panelY; }
		else { g_dragging=false; g_resizing=false; g_monitorDragging=false; }
		return menuOpen||g_monitorDragging;
	}
	if(monitorOpen && mx>=g_monitorX && mx<=g_monitorX+420 && my>=g_monitorY && my<=g_monitorY+90) {
		if(mx>=g_monitorX+382 && my<g_monitorY+28) { InterlockedExchange(&g_monitorOpen,0); _MESSAGE("KHA-OS live monitor: closed"); return true; }
		if(my<g_monitorY+27) { g_monitorDragging=true; g_dragging=g_resizing=false; g_monitorDX=mx-g_monitorX; g_monitorDY=my-g_monitorY; return true; }
		return true;
	}
	if(!menuOpen) return false;
	const int x=g_panelX,y=g_panelY,pw=g_panelW,ph=g_panelH;
	if(mx<x || mx>x+pw || my<y || my>y+ph) return true;
	if(my>=y+55 && my<y+76 && mx<x+250) { MislMotionSettings s; MislMotionGetSettings(&s); MislMotionSetBaseGaitWalk(!s.baseGaitWalk); return true; }
	if(my<y+58) {
		if(mx>=x+pw-44) { InterlockedExchange(&g_open,0); _MESSAGE("KHA-OS menu: closed by window button"); return true; }
		if(my>=y+30 && my<=y+57 && mx>=x+pw-185 && mx<=x+pw-40) { const LONG next=InterlockedCompareExchange(&g_monitorOpen,0,0)?0:1; InterlockedExchange(&g_monitorOpen,next); _MESSAGE("KHA-OS live monitor: %s",next?"opened":"closed"); return true; }
		g_dragging=true; g_resizing=false; g_dragDX=mx-x; g_dragDY=my-y; return true;
	}
	if(mx>=x+pw-25 && my>=y+ph-25) { g_resizing=true; g_dragging=false; return true; }
	if(mx>=x+pw-180 && mx<=x+pw-70 && my>=y+ph-44 && my<=y+ph-8) { MislMotionSaveSettings(); g_savedFlash=true; _MESSAGE("KHA-OS menu: settings saved"); return true; }
	if(my>=y+76 && my<y+76+kMislGroupCount*38) {
		const int row=(my-(y+76))/38;
		if(mx>x+pw-90) { MislMotionSettings s; MislMotionGetSettings(&s); MislMotionSetGroupEnabled(row,!s.enabled[row]); }
		else g_group=row;
		return true;
	}
	const int py=y+234;
	if(my>=py+23 && my<py+23+kMislPhaseCount*29) {
		g_phase=(my-(py+23))/29;
		if(mx>=x+180 && mx<x+380) ChangeValue(false,mx<x+290?-1:1);
		else if(mx>=x+380) { MislMotionSettings s; MislMotionGetSettings(&s); MislMotionClipRange r=s.clipRange[g_group][g_phase][g_direction]; MislMotionSetClipRange(g_group,g_phase,g_direction,!r.enabled,r.startPercent,r.endPercent); }
		return true;
	}
	if(my>=y+380 && my<=y+405 && mx>=x+205 && mx<x+205+8*54) { g_direction=(mx-(x+205))/54; return true; }
	if(my>=y+462 && my<=y+486) { MislMotionSettings s; MislMotionGetSettings(&s); MislMotionSetDirectionSmooth(s.directionSmooth+(mx<x+300?-0.025f:0.025f)); return true; }
	return true;
}
