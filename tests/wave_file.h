// 試験で使う波形ファイル。一時フォルダに書き、使い終わると消す
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

struct WaveFile
{
	std::string path;

	explicit WaveFile(const std::vector<int16_t>& x, int channels = 1, int bits = 16)
	{
		path = (std::filesystem::temp_directory_path() / ("openopk_" + std::to_string(std::random_device{}()) + ".wav")).string();
		std::string b;
		const auto put = [&](uint32_t v, int bytes) {
			for (int i = 0; i < bytes; i++)
				b += static_cast<char>(v >> (i * 8) & 0xff);
		};
		const uint32_t size = static_cast<uint32_t>(x.size() * bits / 8);
		const uint32_t frame = static_cast<uint32_t>(channels * bits / 8);
		b += "RIFF";
		put(36 + size, 4);
		b += "WAVEfmt ";
		put(16, 4);
		put(1, 2);
		put(static_cast<uint32_t>(channels), 2);
		put(18643, 4);
		put(18643 * frame, 4);
		put(frame, 2);
		put(static_cast<uint32_t>(bits), 2);
		b += "data";
		put(size, 4);
		for (int v : x)
			put(static_cast<uint32_t>(v), bits / 8);
		std::ofstream(path, std::ios::binary) << b;
	}

	WaveFile(const WaveFile&) = delete;
	WaveFile& operator=(const WaveFile&) = delete;

	~WaveFile()
	{
		std::error_code ec;
		std::filesystem::remove(path, ec);
	}
};
