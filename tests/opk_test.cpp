// 外側の約束（fmgen に準じた呼び方）の試験。失敗は終了コードと標準エラーで知らせ、窓は出さない。

#include "opk.h"
#include "wave_file.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace
{
	int failures = 0;

	void Check(bool ok, const char* what)
	{
		if (!ok)
		{
			std::fprintf(stderr, "NG: %s\n", what);
			failures++;
		}
	}

	void Tone(FM::OPK& chip, int pan)
	{
		const unsigned regs[][2] = { { 0x20, 0xff }, { 0x12, 0x01 }, { 0x22, 0x00 }, { 0x30, 0xf0 }, { 0x32, 0xf0 }, { 0x40, 0x00 },
			{ 0x42, 0x00 }, { 0x70, 0x80u | static_cast<unsigned>(pan) << 5 }, { 0x52, 0x94 }, { 0x62, 0x00 }, { 0x12, 0x81 } };
		for (const auto& r : regs)
			chip.SetReg(r[0], r[1]);
	}

	void Peak(const std::vector<FM::Sample>& v, int& left, int& right)
	{
		left = right = 0;
		for (size_t i = 0; i < v.size(); i += 2)
		{
			left = std::abs(v[i]) > left ? std::abs(v[i]) : left;
			right = std::abs(v[i + 1]) > right ? std::abs(v[i + 1]) : right;
		}
	}
}

int main()
{
	constexpr int kCount = 4800;
	int l, r;

	{
		FM::OPK2 chip;
		Check(!chip.Init(3579545, 0), "rate 0 を断る");
		Check(!chip.Init(0, 48000), "clock 0 を断る");
		Check(chip.Init(3579545, 48000), "Init");
		std::vector<FM::Sample> v(kCount * 2, 0);
		chip.Mix(v.data(), kCount);
		Peak(v, l, r);
		Check(l == 0 && r == 0, "リセット直後は無音");
		Tone(chip, 3);
		Check(chip.GetReg(0x52) == 0x94, "GetReg は最後に書いた値");
		chip.Mix(v.data(), kCount);
		Peak(v, l, r);
		Check(l > 3000 && l < 5000 && r == l, "1 音が両側に出る");

		std::vector<FM::Sample> w(kCount * 2, 1000000);
		chip.SetChannelMask(1);
		chip.Mix(w.data(), 100);
		chip.Mix(w.data(), kCount);
		Check(w[kCount * 2 - 1] == 1000000, "消音したチャンネルは dest を変えない");
		chip.SetChannelMask(0);
		std::fill(w.begin(), w.end(), 1000000);
		chip.Mix(w.data(), kCount);
		Peak(w, l, r);
		Check(l > 1003000, "Mix は加算する");

		std::fill(v.begin(), v.end(), 0);
		chip.SetVolume(-40);
		chip.Mix(v.data(), kCount);
		Peak(v, l, r);
		Check(l > 300 && l < 500, "SetVolume(-40) は約 -20dB");

		const auto play = [&] {
			std::fill(v.begin(), v.end(), 0);
			Tone(chip, 3);
			chip.Mix(v.data(), kCount);
			Peak(v, l, r);
			return l;
		};
		chip.SetVolume(0);
		chip.SetDACCurve(true);
		chip.Reset();
		Check(play() > 5500, "SetDACCurve は Reset の後も残る");
		chip.Init(3579545, 48000);
		Check(play() < 4500, "Init で DAC の歪みは外れる");
	}
	for (int pan = 1; pan <= 2; pan++)
	{
		FM::OPK chip;
		chip.Init(3579545, 44100);
		Tone(chip, pan);
		std::vector<FM::Sample> v(kCount * 2, 0);
		chip.Mix(v.data(), kCount);
		Peak(v, l, r);
		Check(pan == 1 ? l > 3000 && r == 0 : r > 3000 && l == 0, "L/R の片側だけに出る");
	}
	{
		FM::OPK2 chip;
		const std::vector<int16_t> wave(5000, 8000);
		std::vector<int16_t> shaped = wave;
		shaped[0] = 0;
		const auto play = [&](unsigned number, unsigned mask = 0) {
			std::vector<FM::Sample> v(kCount * 2, 0);
			chip.SetReg(0x01, 0xff);
			chip.SetReg(0x81, number << 4);
			chip.SetReg(0x84, 0);
			chip.SetChannelMask(mask);
			chip.Mix(v.data(), kCount);     // 前の音の残りを流す
			std::fill(v.begin(), v.end(), 0);
			chip.SetReg(0x84, 2);
			chip.Mix(v.data(), kCount);
			Peak(v, l, r);
			return std::abs(l - r) * 20 <= l ? l : -1;     // 左右の大きさは数 % 違う
		};

		Check(chip.LoadRhythmSample(WaveFile(shaped).path.c_str()), "Init の前に波形を読む");
		chip.Init(3579545, 48000);
		Check(play(5) > 8000, "リズムが両側に出る");
		Check(play(1) == 0, "短い波形の、足りない所は無音");
		Check(play(5, 0x200) == 0, "リズムの ch1 は bit 9 で消音する");
		Check(!chip.LoadRhythmSample(nullptr), "nullptr を断る");
		Check(!chip.LoadRhythmSample("no such file.wav"), "無いファイルを断る");
		Check(!chip.LoadRhythmSample(WaveFile(wave, 2).path.c_str()), "ステレオを断る");
		Check(!chip.LoadRhythmSample(WaveFile(wave, 1, 8).path.c_str()), "8 ビットを断る");
		Check(!chip.LoadRhythmSample(WaveFile({}).path.c_str()), "空の波形を断る");
		chip.Reset();
		Check(play(5) > 8000, "読めなかったときとリセットの後は、前の波形が残る");
	}
	std::printf(failures ? "%d failed\n" : "ok\n", failures);
	return failures != 0;
}
