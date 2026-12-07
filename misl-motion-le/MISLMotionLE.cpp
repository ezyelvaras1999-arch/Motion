// MISLMotionLE: first-stage direct MISL reader for Skyrim Legendary Edition.
// The FreeClimb LE source informed LE runtime research; this plugin has no runtime dependency on FreeClimb.

#include "skse/PluginAPI.h"
#include "skse/skse_version.h"
#include "common/IDebugLog.h"
#include "MislReader.h"

#include <shlobj.h>
#include <stdio.h>

#define PLUGIN_NAME "MISLMotionLE"
#define PLUGIN_LOG_FILE "\\My Games\\Skyrim\\SKSE\\MISLMotionLE.log"
#define MISL_PATH "Data\\SKSE\\Plugins\\MISMotionMatching.misl"

static PluginHandle g_pluginHandle = kPluginHandle_Invalid;
static SKSEMessagingInterface * g_messaging = NULL;
static volatile LONG g_readerStarted = 0;

namespace
{
	void OnMessage(SKSEMessagingInterface::Message * message);

	DWORD WINAPI InspectMislThread(LPVOID)
	{
		_MESSAGE("MISL reader: opening %s read-only", MISL_PATH);
		MislInspectReport report = {};
		char error[512] = { 0 };
		if(!MislInspectFile(MISL_PATH, &report, error, sizeof(error)))
		{
			_MESSAGE("MISL reader: FAILED - %s", error);
			return 0;
		}
		_MESSAGE("MISL reader: container v%u, %u sections, %u catalog clips", report.version, report.sectionCount, report.clipCount);
		_MESSAGE("MISL reader: file %I64u bytes; %I64u samples; META %I64u bytes; FEAT %I64u bytes",
			(unsigned __int64)report.fileBytes, (unsigned __int64)report.sampleCount,
			(unsigned __int64)report.metaBytes, (unsigned __int64)report.featureBytes);
		_MESSAGE("MISL reader: catalog is indexed; pose and feature sections were not loaded into memory");
		return 0;
	}

	void OnMessage(SKSEMessagingInterface::Message * message)
	{
		if(!message || message->type != SKSEMessagingInterface::kMessage_DataLoaded) return;
		if(InterlockedCompareExchange(&g_readerStarted, 1, 0) != 0) return;
		HANDLE thread = CreateThread(NULL, 0, InspectMislThread, NULL, 0, NULL);
		if(thread) CloseHandle(thread);
		else _MESSAGE("MISL reader: FAILED to start background reader thread");
	}
}

extern "C"
{
	bool SKSEPlugin_Query(const SKSEInterface * skse, PluginInfo * info)
	{
		if(!skse || !info) return false;
		gLog.OpenRelative(CSIDL_MYDOCUMENTS, PLUGIN_LOG_FILE);
		_MESSAGE("MISLMotionLE phase 1 (built " __DATE__ " " __TIME__ ")");
		info->infoVersion = PluginInfo::kInfoVersion;
		info->name = PLUGIN_NAME;
		info->version = 1;
		g_pluginHandle = skse->GetPluginHandle();
		if(skse->isEditor) { _MESSAGE("ABORTING: loaded in the editor"); return false; }
		if(skse->runtimeVersion != RUNTIME_VERSION_1_9_32_0)
		{
			_MESSAGE("ABORTING: unsupported Skyrim LE runtime %08X", skse->runtimeVersion);
			return false;
		}
		return true;
	}

	bool SKSEPlugin_Load(const SKSEInterface * skse)
	{
		if(!skse) return false;
		g_messaging = (SKSEMessagingInterface *)skse->QueryInterface(kInterface_Messaging);
		if(!g_messaging || !g_messaging->RegisterListener(g_pluginHandle, "SKSE", OnMessage))
		{
			_MESSAGE("ABORTING: SKSE messaging interface unavailable");
			return false;
		}
		_MESSAGE("loaded; waiting for DataLoaded before reading the MISL catalog");
		return true;
	}
}
