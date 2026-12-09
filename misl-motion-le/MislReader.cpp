#include "MislReader.h"
#include "external/nlohmann/json.hpp"

#include <string>
#include <vector>
#include <exception>
#include <stdio.h>
#include <string.h>

namespace
{
	struct Section
	{
		char tag[5];
		uint64_t offset;
		uint64_t length;
	};

	uint32_t ReadU32LE(const unsigned char * p)
	{
		return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
	}

	uint64_t ReadU64LE(const unsigned char * p)
	{
		uint64_t value = 0;
		for(int i = 7; i >= 0; --i) value = (value << 8) | p[i];
		return value;
	}

	bool ReadAt(HANDLE file, uint64_t offset, void * destination, DWORD bytes)
	{
		LARGE_INTEGER position;
		position.QuadPart = (LONGLONG)offset;
		if(!SetFilePointerEx(file, position, NULL, FILE_BEGIN)) return false;
		DWORD readBytes = 0;
		return ReadFile(file, destination, bytes, &readBytes, NULL) && readBytes == bytes;
	}

	void SetError(char * target, size_t capacity, const char * message)
	{
		if(target && capacity) _snprintf_s(target, capacity, _TRUNCATE, "%s", message ? message : "unknown error");
	}
}

bool MislInspectFile(const char * path, MislInspectReport * report, char * error, size_t errorCapacity)
{
	if(report) memset(report, 0, sizeof(*report));
	if(error && errorCapacity) error[0] = 0;
	if(!path || !report) { SetError(error, errorCapacity, "invalid argument"); return false; }

	HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if(file == INVALID_HANDLE_VALUE) { SetError(error, errorCapacity, "could not open MISL file"); return false; }

	LARGE_INTEGER size;
	if(!GetFileSizeEx(file, &size) || size.QuadPart < 12)
	{
		CloseHandle(file); SetError(error, errorCapacity, "file is too small"); return false;
	}

	unsigned char header[12] = { 0 };
	if(!ReadAt(file, 0, header, sizeof(header)) || memcmp(header, "MISL", 4) != 0)
	{
		CloseHandle(file); SetError(error, errorCapacity, "invalid MISL signature"); return false;
	}

	const uint32_t version = ReadU32LE(header + 4);
	const uint32_t sectionCount = ReadU32LE(header + 8);
	if(version != 1 || sectionCount == 0 || sectionCount > 64)
	{
		CloseHandle(file); SetError(error, errorCapacity, "unsupported MISL version or section count"); return false;
	}

	const uint64_t directoryBytes = (uint64_t)sectionCount * 20;
	if(12 + directoryBytes > (uint64_t)size.QuadPart)
	{
		CloseHandle(file); SetError(error, errorCapacity, "section directory is outside the file"); return false;
	}

	std::vector<unsigned char> directory;
	try { directory.resize((size_t)directoryBytes); }
	catch(...) { CloseHandle(file); SetError(error, errorCapacity, "not enough memory for section directory"); return false; }
	if(!ReadAt(file, 12, directory.data(), (DWORD)directoryBytes))
	{
		CloseHandle(file); SetError(error, errorCapacity, "could not read section directory"); return false;
	}

	Section meta = {}, flag = {}, auxq = {}, outq = {}, outt = {}, yaw = {}, features = {};
	for(uint32_t i = 0; i < sectionCount; ++i)
	{
		const unsigned char * entry = directory.data() + (size_t)i * 20;
		Section current = {};
		memcpy(current.tag, entry, 4); current.tag[4] = 0;
		current.offset = ReadU64LE(entry + 4);
		current.length = ReadU64LE(entry + 12);
		if(current.offset > (uint64_t)size.QuadPart || current.length > (uint64_t)size.QuadPart - current.offset)
		{
			CloseHandle(file); SetError(error, errorCapacity, "section range is outside the file"); return false;
		}
		if(strcmp(current.tag, "META") == 0) meta = current;
		else if(strcmp(current.tag, "FLAG") == 0) flag = current;
		else if(strcmp(current.tag, "AUXQ") == 0) auxq = current;
		else if(strcmp(current.tag, "OUTQ") == 0) outq = current;
		else if(strcmp(current.tag, "OUTT") == 0) outt = current;
		else if(strcmp(current.tag, "YAWR") == 0) yaw = current;
		else if(strcmp(current.tag, "FEAT") == 0) features = current;
	}

	if(!flag.length || !auxq.length || !outq.length || !outt.length || !yaw.length || !features.length)
	{
		CloseHandle(file); SetError(error, errorCapacity, "MISL v1 is missing one or more pose/feature sections"); return false;
	}
	const uint64_t samples = flag.length;
	if(samples > UINT64_MAX / 904 || auxq.length != samples * 904 || outq.length != samples * 104 ||
		outt.length != samples * 156 || yaw.length != samples * 4 || features.length != samples * 108)
	{
		CloseHandle(file); SetError(error, errorCapacity, "pose/feature section sizes do not match the MISL v1 sample layout"); return false;
	}
	if(!meta.length || meta.length > 96ULL * 1024ULL * 1024ULL)
	{
		CloseHandle(file); SetError(error, errorCapacity, "META section is missing or exceeds the 96 MiB safety limit"); return false;
	}

	std::vector<char> jsonBytes;
	try { jsonBytes.resize((size_t)meta.length); }
	catch(...) { CloseHandle(file); SetError(error, errorCapacity, "not enough memory for MISL catalog"); return false; }
	if(!ReadAt(file, meta.offset, jsonBytes.data(), (DWORD)meta.length))
	{
		CloseHandle(file); SetError(error, errorCapacity, "could not read MISL catalog"); return false;
	}
	CloseHandle(file);

	try
	{
		const nlohmann::json catalog = nlohmann::json::parse(jsonBytes.begin(), jsonBytes.end());
		if(!catalog.is_object() || !catalog.contains("clips") || !catalog["clips"].is_array())
		{
			SetError(error, errorCapacity, "catalog does not contain a clips array"); return false;
		}
		if(catalog["clips"].size() > 100000)
		{
			SetError(error, errorCapacity, "catalog clip count is outside the supported range"); return false;
		}
		report->version = version;
		report->sectionCount = sectionCount;
		report->clipCount = (uint32_t)catalog["clips"].size();
		report->fileBytes = (uint64_t)size.QuadPart;
		report->sampleCount = flag.length;
		report->metaBytes = meta.length;
		report->featureBytes = features.length;
		return true;
	}
	catch(const std::exception & e)
	{
		SetError(error, errorCapacity, e.what()); return false;
	}
	catch(...)
	{
		SetError(error, errorCapacity, "catalog JSON parse failed"); return false;
	}
}

