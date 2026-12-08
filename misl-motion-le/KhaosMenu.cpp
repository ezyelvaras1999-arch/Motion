#include "KhaosMenu.h"
#include "MislMotion.h"
#include <windows.h>
#include <d3d9.h>
#include <stdint.h>

// KHA-OS v2 plugin ABI. Rendering uses the game's D3DX9 runtime when available.
struct KHAOS_PluginInfo { unsigned int apiVersion, structSize, flags; const char *pluginId, *displayName, *category, *dllName, *originalHotkey, *description; };
struct ID3DXFont : IUnknown {
	virtual HRESULT STDMETHODCALLTYPE GetDevice(IDirect3DDevice9 **) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetDescA(void *) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetDescW(void *) = 0;
	virtual HDC STDMETHODCALLTYPE GetDC() = 0;
	virtual HRESULT STDMETHODCALLTYPE GetGlyphData(UINT, IDirect3DTexture9 **, RECT *, POINT *) = 0;
	virtual HRESULT STDMETHODCALLTYPE PreloadCharacters(UINT, UINT) = 0;
	virtual HRESULT STDMETHODCALLTYPE PreloadGlyphs(UINT, UINT) = 0;
	virtual HRESULT STDMETHODCALLTYPE PreloadTextA(LPCSTR, INT) = 0;
	virtual HRESULT STDMETHODCALLTYPE PreloadTextW(LPCWSTR, INT) = 0;
	virtual INT STDMETHODCALLTYPE DrawTextA(void *, LPCSTR, INT, RECT *, DWORD, D3DCOLOR) = 0;
	virtual INT STDMETHODCALLTYPE DrawTextW(void *, LPCWSTR, INT, RECT *, DWORD, D3DCOLOR) = 0;
	virtual HRESULT STDMETHODCALLTYPE OnLostDevice() = 0;
	virtual HRESULT STDMETHODCALLTYPE OnResetDevice() = 0;
};
typedef HRESULT (WINAPI * CreateFontFn)(IDirect3DDevice9 *, INT, UINT, UINT, UINT, BOOL, DWORD, DWORD, DWORD, DWORD, LPCSTR, ID3DXFont **);

namespace {
volatile LONG g_open = 0;
volatile LONG g_hosted = 0;
int g_group = 1;
int g_phase = 0;
int g_width = 0, g_height = 0;
IDirect3DDevice9 *g_device = NULL;
ID3DXFont *g_font = NULL;
HMODULE g_d3dx = NULL;
const char *g_groups[] = { "Parado / viradas", "Andar", "Correr", "Sprint" };
const char *g_phases[] = { "Inicio", "Ciclo", "Paragem", "Transicao" };

void Text(ID3DXFont *font, int x, int y, int w, const char *s, D3DCOLOR color)
{
	RECT r = { x, y, x + w, y + 30 };
	font->DrawTextA(NULL, s, -1, &r, DT_LEFT | DT_NOCLIP, color);
}
void Box(IDirect3DDevice9 *d, float x, float y, float w, float h, D3DCOLOR color)
{
	struct V { float x,y,z,rhw; D3DCOLOR c; } v[4] = {{x-.5f,y-.5f,0,1,color},{x+w-.5f,y-.5f,0,1,color},{x-.5f,y+h-.5f,0,1,color},{x+w-.5f,y+h-.5f,0,1,color}};
	d->SetTexture(0, NULL); d->SetVertexShader(NULL); d->SetPixelShader(NULL); d->SetFVF(D3DFVF_XYZRHW|D3DFVF_DIFFUSE);
	d->SetRenderState(D3DRS_ZENABLE,FALSE); d->SetRenderState(D3DRS_ALPHABLENDENABLE,TRUE); d->SetRenderState(D3DRS_SRCBLEND,D3DBLEND_SRCALPHA); d->SetRenderState(D3DRS_DESTBLEND,D3DBLEND_INVSRCALPHA);
	d->SetRenderState(D3DRS_SCISSORTESTENABLE,FALSE);
	d->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,2,v,sizeof(V));
}
void EnsureFont(IDirect3DDevice9 *d)
{
	if(g_device != d) { if(g_font) { g_font->Release(); g_font=NULL; } g_device=d; }
	if(g_font || !d) return;
	if(!g_d3dx) g_d3dx=LoadLibraryA("d3dx9_42.dll");
	if(!g_d3dx) return;
	CreateFontFn create=(CreateFontFn)GetProcAddress(g_d3dx,"D3DXCreateFontA");
	if(create) create(d,20,0,FW_NORMAL,1,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,"Arial",&g_font);
}
void GetSettings(MislMotionSettings &s) { MislMotionGetSettings(&s); }
void ChangeValue(bool duration, int delta)
{
	MislMotionSettings s; GetSettings(s);
	float speed=s.speed[g_group][g_phase], seconds=s.duration[g_group][g_phase];
	if(duration) seconds += delta * 0.05f; else speed += delta * 0.05f;
	if(speed < .25f) speed=.25f; if(speed > 2.5f) speed=2.5f;
	if(seconds < 0) seconds=0; if(seconds > 10) seconds=10;
	MislMotionSetPhase(g_group,g_phase,speed,seconds);
}
void ChangeSmooth(int delta)
{
	MislMotionSettings s; GetSettings(s);
	MislMotionSetDirectionSmooth(s.directionSmooth + delta * 0.025f);
}
}

void KhaosMenuToggle() { InterlockedExchange(&g_open, g_open ? 0 : 1); }
bool KhaosMenuOpen() { return InterlockedCompareExchange(&g_open,0,0)!=0; }

extern "C" __declspec(dllexport) bool KHAOS_Query(KHAOS_PluginInfo *info)
{
	if(!info || info->structSize < sizeof(KHAOS_PluginInfo) || info->apiVersion < 1) return false;
	info->apiVersion=2; info->structSize=sizeof(KHAOS_PluginInfo); info->flags=0;
	info->pluginId="mislmotion.le"; info->displayName="MISL Motion LE"; info->category="Animation";
	info->dllName="MISLMotionLE.dll"; info->originalHotkey="None"; info->description="Ground locomotion tuning for MISL animations";
	return true;
}
extern "C" __declspec(dllexport) void KHAOS_SetHosted(bool hosted) { InterlockedExchange(&g_hosted,hosted?1:0); if(!hosted) InterlockedExchange(&g_open,0); }
extern "C" __declspec(dllexport) void KHAOS_ToggleMenu() { KhaosMenuToggle(); }
extern "C" __declspec(dllexport) bool KHAOS_IsMenuOpen() { return KhaosMenuOpen(); }
extern "C" __declspec(dllexport) void KHAOS_RenderFrame(void *, void *device, int width, int height)
{
	if(!KhaosMenuOpen() || !device || width<640 || height<480) return;
	IDirect3DDevice9 *d=(IDirect3DDevice9 *)device; EnsureFont(d); if(!g_font) return;
	IDirect3DStateBlock9 *state=NULL; if(FAILED(d->CreateStateBlock(D3DSBT_ALL,&state)) || !state) return; state->Capture();
	const int x=width/2-310, y=height/2-250; g_width=width; g_height=height;
	Box(d,(float)x,(float)y,620,500,0xF0182029); Box(d,(float)x,(float)y,620,3,0xFFD9BE7F);
	Text(g_font,x+24,y+18,570,"KHA-OS  |  MISL MOTION LE",0xFFD9BE7F);
	Text(g_font,x+24,y+52,570,"Escolhe um grupo. Desativado oculta os controlos do grupo.",0xFFEDE7D6);
	MislMotionSettings s; GetSettings(s);
	for(int i=0;i<kMislGroupCount;++i) {
		int rowY=y+90+i*43; Box(d,(float)(x+20),(float)rowY,580,36,i==g_group?0xFF344657:0xFF252E38);
		Text(g_font,x+32,rowY+7,550,g_groups[i],s.enabled[i]?0xFFEDE7D6:0xFF9AA3AD);
		Text(g_font,x+540,rowY+7,48,s.enabled[i]?"ON":"OFF",s.enabled[i]?0xFF8FD18F:0xFFE58A8A);
	}
	if(s.enabled[g_group]) {
		int py=y+274;
		Text(g_font,x+26,py,250,"FASE",0xFF9AA3AD); Text(g_font,x+220,py,180,"VELOCIDADE",0xFF9AA3AD); Text(g_font,x+420,py,170,"DURACAO",0xFF9AA3AD);
		for(int p=0;p<kMislPhaseCount;++p) {
			int rowY=py+25+p*34; if(p==g_phase) Box(d,(float)(x+20),(float)rowY,580,31,0xFF344657);
			Text(g_font,x+28,rowY+5,180,g_phases[p],0xFFEDE7D6);
			char value[80]; _snprintf_s(value,sizeof(value),_TRUNCATE,"-  %.2fx  +",s.speed[g_group][p]); Text(g_font,x+220,rowY+5,190,value,0xFFEDE7D6);
			if(s.duration[g_group][p]<=0.001f) strcpy_s(value,"-  clip default  +"); else _snprintf_s(value,sizeof(value),_TRUNCATE,"-  %.2fs  +",s.duration[g_group][p]);
			Text(g_font,x+420,rowY+5,180,value,0xFFEDE7D6);
		}
		Text(g_font,x+26,py+170,570,"Clique em -/+ para alterar velocidade ou duracao.",0xFF9AA3AD);
		const char * limitation = g_group==kMislIdle ? "Parado/viradas: animacoes ainda nao ligadas." :
			(g_group==kMislSprint ? "Sprint usa clips de Correr; valores sao separados." : "Paragem/transicao guardadas; animacoes nao ligadas.");
		Text(g_font,x+26,py+196,570,limitation,0xFFE58A8A);
	}
	char smooth[96]; _snprintf_s(smooth,sizeof(smooth),_TRUNCATE,"Suavizacao da pose na direcao:  -   %.3fs   +",s.directionSmooth);
	Text(g_font,x+26,y+438,570,smooth,0xFFD9BE7F);
	Text(g_font,x+26,y+467,570,"Clique nos valores +/-; setas alteram valores; ESC fecha.",0xFF9AA3AD);
	state->Apply(); state->Release();
}
extern "C" __declspec(dllexport) bool KHAOS_ProcessWndProc(void *, unsigned int msg, uintptr_t wp, intptr_t lp)
{
	if(!KhaosMenuOpen()) return false;
	if(msg==0x0100 && wp==0x1B) { InterlockedExchange(&g_open,0); return true; }
	if(msg==0x0100 && (wp==VK_LEFT || wp==VK_RIGHT)) { ChangeValue(false,wp==VK_LEFT?-1:1); return true; }
	if(msg==0x0100 && (wp==VK_UP || wp==VK_DOWN)) { ChangeValue(true,wp==VK_UP?1:-1); return true; }
	if(msg!=0x0201) return msg>=0x0200 && msg<=0x020E;
	int mx=(int)(int16_t)(lp&0xFFFF), my=(int)(int16_t)((lp>>16)&0xFFFF), x=g_width/2-310, y=g_height/2-250;
	if(mx<x || mx>x+620 || my<y || my>y+500) return true;
	if(my>=y+90 && my<y+90+kMislGroupCount*43) {
		int row=(my-(y+90))/43;
		if(mx>x+520) { MislMotionSettings s; GetSettings(s); MislMotionSetGroupEnabled(row,!s.enabled[row]); }
		else g_group=row;
		return true;
	}
	int py=y+274;
	if(my>=py+25 && my<py+25+kMislPhaseCount*34) {
		g_phase=(my-(py+25))/34;
		if(mx>=x+190 && mx<x+390) ChangeValue(false,mx<x+300?-1:1);
		else if(mx>=x+390) ChangeValue(true,mx<x+490?-1:1);
		return true;
	}
	if(my>=y+430 && my<=y+460) { ChangeSmooth(mx<x+310?-1:1); return true; }
	if(my<y+70 || my>y+440) InterlockedExchange(&g_open,0);
	return true;
}
