// score.py の plan の出力を openOPK に流し、16bit ステレオの WAV にする。
//
//     opkrender PLAN.txt OUT.wav [標本化周波数 = 48000] [クロック = 3579545] [音量 = 0] [リズムの波形.wav か -] [DAC の歪み = 0]

#include "opk.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

int main(int argc, char** argv)
{
	if (argc < 3)
		return std::fprintf(stderr, "usage: opkrender PLAN.txt OUT.wav [rate] [clock] [volume] [rhythm.wav|-] [dac]\n"), 2;
	const unsigned rate = argc > 3 ? std::atoi(argv[3]) : 48000;
	const unsigned clock = argc > 4 ? std::atoi(argv[4]) : 3579545;
	std::FILE* in = std::fopen(argv[1], "r");
	if (!in)
		return std::fprintf(stderr, "cannot open %s\n", argv[1]), 1;
	FM::OPK2 chip;
	if (!chip.Init(clock, rate))
		return 1;
	chip.SetVolume(argc > 5 ? std::atoi(argv[5]) : 0);

	chip.SetDACCurve(argc > 7 && std::atoi(argv[7]));

	if (argc > 6 && std::strcmp(argv[6], "-") && !chip.LoadRhythmSample(argv[6]))
		return std::fprintf(stderr, "cannot read %s\n", argv[6]), 1;

	std::vector<FM::Sample> pcm;
	const auto run = [&](double t) {
		const size_t want = static_cast<size_t>(t * rate) * 2;
		if (want <= pcm.size())
			return;
		const size_t have = pcm.size();
		pcm.resize(want, 0);
		chip.Mix(&pcm[have], static_cast<int>((want - have) / 2));
	};
	char line[128];
	while (std::fgets(line, sizeof line, in))
	{
		double t;
		unsigned reg, val;
		const int n = std::sscanf(line, "%lf %x %x", &t, &reg, &val);
		if (n < 1)
			continue;
		run(t);
		if (n == 3)
			chip.SetReg(reg, val);
	}
	std::fclose(in);

	std::vector<int16_t> out(pcm.size());
	std::transform(pcm.begin(), pcm.end(), out.begin(), [](FM::Sample v) { return static_cast<int16_t>(std::clamp<int64_t>(v, -32768, 32767)); });
	std::FILE* f = std::fopen(argv[2], "wb");
	if (!f)
		return std::fprintf(stderr, "cannot open %s\n", argv[2]), 1;
	const uint32_t bytes = static_cast<uint32_t>(out.size() * 2);
	const auto u32 = [f](uint32_t v) { std::fwrite(&v, 4, 1, f); };
	const auto u16 = [f](uint16_t v) { std::fwrite(&v, 2, 1, f); };
	std::fwrite("RIFF", 1, 4, f), u32(36 + bytes), std::fwrite("WAVEfmt ", 1, 8, f), u32(16);
	u16(1), u16(2), u32(rate), u32(rate * 4), u16(4), u16(16);
	std::fwrite("data", 1, 4, f), u32(bytes), std::fwrite(out.data(), 2, out.size(), f);
	std::fclose(f);
	return 0;
}
