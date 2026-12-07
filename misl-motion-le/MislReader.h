#pragma once

#include <windows.h>
#include <stddef.h>
#include <stdint.h>

struct MislInspectReport
{
	uint32_t version;
	uint32_t sectionCount;
	uint32_t clipCount;
	uint64_t fileBytes;
	uint64_t sampleCount;
	uint64_t metaBytes;
	uint64_t featureBytes;
};

bool MislInspectFile(const char * path, MislInspectReport * report, char * error, size_t errorCapacity);
