#pragma once
#include <Windows.h>
#include <cstdint>
#include <string>
#include <vector>

std::string B64Encode(const std::string& in);
std::string B64Decode(const std::string& in);
std::string Hex(const uint8_t* d, size_t n);
std::string HexEncode(const std::string& s);
std::string HexDecode(const std::string& h);
bool RandomBytes(uint8_t* out, size_t n);
bool ComputeHash(const std::string& algo, const std::string& data, std::string& hexOut);
bool ComputeHmac(const std::string& algo, const std::string& key, const std::string& data, std::string& b64Out);
bool AesCbc(bool encrypt, const std::string& input, const std::string& keyIn,
            const std::string& ivIn, const std::string& mode, std::string& out);
std::string LZ4Compress(const std::string& in);
bool LZ4Decompress(const std::string& in, size_t rawSize, std::string& out);
