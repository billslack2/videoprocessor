#pragma once

#include <windows.h>
#include <bcrypt.h>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <sstream>
#include <vector>

namespace VpDigest {
inline std::string Sha256Hex(const void* data, size_t size)
{
	BCRYPT_ALG_HANDLE algorithm = nullptr;
	BCRYPT_HASH_HANDLE hash = nullptr;
	DWORD objectBytes = 0;
	DWORD hashBytes = 0;
	DWORD resultBytes = 0;
	std::vector<uint8_t> object;
	std::vector<uint8_t> digest;
	NTSTATUS status = BCryptOpenAlgorithmProvider(&algorithm,
		BCRYPT_SHA256_ALGORITHM, nullptr, 0);
	if (status >= 0) status = BCryptGetProperty(algorithm,
		BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objectBytes),
		sizeof(objectBytes), &resultBytes, 0);
	if (status >= 0) status = BCryptGetProperty(algorithm,
		BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashBytes),
		sizeof(hashBytes), &resultBytes, 0);
	if (status >= 0)
	{
		object.resize(objectBytes);
		digest.resize(hashBytes);
		status = BCryptCreateHash(algorithm, &hash, object.data(),
			static_cast<ULONG>(object.size()), nullptr, 0, 0);
	}
	const uint8_t* bytes = static_cast<const uint8_t*>(data);
	while (status >= 0 && size > 0)
	{
		const ULONG chunk = static_cast<ULONG>(std::min<size_t>(
			size, (std::numeric_limits<ULONG>::max)()));
		status = BCryptHashData(hash, const_cast<PUCHAR>(bytes), chunk, 0);
		bytes += chunk;
		size -= chunk;
	}
	if (status >= 0) status = BCryptFinishHash(hash, digest.data(),
		static_cast<ULONG>(digest.size()), 0);
	if (hash) BCryptDestroyHash(hash);
	if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
	if (status < 0) return {};
	std::ostringstream result;
	result << std::hex << std::setfill('0');
	for (const uint8_t byte : digest)
		result << std::setw(2) << static_cast<unsigned int>(byte);
	return result.str();
}
}
