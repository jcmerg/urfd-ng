// vocoder -- encodes/decodes raw 8 kHz s16le PCM with the vocoders tcd uses
//
//   vocoder enc <codec> <in.raw> <out.frames>
//   vocoder dec <codec> <in.frames> <out.raw>
//
// codec: c2_3200 (8 bytes / 20 ms), c2_1600 (8 bytes / 40 ms),
//        imbe (11 bytes / 20 ms),
//        dstar, dmr (9 bytes / 20 ms, through the tcd codec plugin $VOCODER_PLUGIN)
//
// Built against tcd's own codec2 and imbe sources, so the test clients speak
// exactly the vocoders tcd speaks.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <vector>

#include "codec2.h"
#include "imbe_vocoder_api.h"
#include "CodecPlugin.h"

static std::vector<uint8_t> readAll(const char *path)
{
	std::vector<uint8_t> v;
	FILE *f = fopen(path, "rb");
	if (!f) { perror(path); exit(1); }
	uint8_t buf[4096];
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
		v.insert(v.end(), buf, buf + n);
	fclose(f);
	return v;
}

static void writeAll(const char *path, const void *data, size_t len)
{
	FILE *f = fopen(path, "wb");
	if (!f) { perror(path); exit(1); }
	if (len && fwrite(data, 1, len, f) != len) { perror(path); exit(1); }
	fclose(f);
}

static const tcd_codec_plugin *loadPlugin()
{
	const char *path = getenv("VOCODER_PLUGIN");
	if (!path || !*path) { fprintf(stderr, "VOCODER_PLUGIN is not set: no tcd codec plugin for AMBE\n"); exit(1); }
	void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
	if (!h) { fprintf(stderr, "%s\n", dlerror()); exit(1); }
	auto func = reinterpret_cast<tcd_codec_plugin_func>(dlsym(h, "tcd_codec_plugin"));
	const tcd_codec_plugin *p = func ? func() : nullptr;
	// as tcd: any api from TCD_CODEC_API_MIN on; only encode and decode are used
	if (!p || p->api < TCD_CODEC_API_MIN || p->api > TCD_CODEC_API) { fprintf(stderr, "no tcd codec plugin of API %d to %d\n", TCD_CODEC_API_MIN, TCD_CODEC_API); exit(1); }
	if (p->init()) { fprintf(stderr, "plugin init failed\n"); exit(1); }
	return p;
}

int main(int argc, char *argv[])
{
	if (argc != 5) {
		fprintf(stderr, "usage: %s enc|dec <c2_3200|c2_1600|imbe|dstar|dmr> <in> <out>\n", argv[0]);
		return 1;
	}
	const std::string op(argv[1]), codec(argv[2]);
	const bool enc = op == "enc";
	if (!enc && op != "dec") { fprintf(stderr, "enc or dec\n"); return 1; }

	size_t samples = 160, fsize;
	if (codec == "c2_3200") fsize = 8;
	else if (codec == "c2_1600") { fsize = 8; samples = 320; }
	else if (codec == "imbe") fsize = 11;
	else if (codec == "dstar" || codec == "dmr") fsize = 9;
	else { fprintf(stderr, "unknown codec %s\n", codec.c_str()); return 1; }

	const auto in = readAll(argv[3]);
	const size_t inUnit = enc ? samples * 2 : fsize;
	const size_t frames = in.size() / inUnit;
	std::vector<uint8_t> out(frames * (enc ? fsize : samples * 2));

	if (codec.rfind("c2_", 0) == 0) {
		CCodec2 c2(codec == "c2_3200");
		for (size_t i = 0; i < frames; i++) {
			if (enc) c2.codec2_encode(&out[i * fsize], reinterpret_cast<const short *>(&in[i * inUnit]));
			else     c2.codec2_decode(reinterpret_cast<short *>(&out[i * samples * 2]), &in[i * fsize]);
		}
	} else if (codec == "imbe") {
		imbe_vocoder v;
		for (size_t i = 0; i < frames; i++) {
			int16_t pcm[160];
			uint8_t f[11];
			if (enc) {
				memcpy(pcm, &in[i * inUnit], sizeof(pcm));
				v.encode_4400(pcm, f);
				memcpy(&out[i * fsize], f, 11);
			} else {
				memcpy(f, &in[i * fsize], 11);
				v.decode_4400(pcm, f);
				memcpy(&out[i * 320], pcm, sizeof(pcm));
			}
		}
	} else {
		const tcd_codec_plugin *p = loadPlugin();
		const uint32_t c = codec == "dmr" ? TCD_CODEC_DMR : TCD_CODEC_DSTAR;
		void *st = p->open(c);
		if (!st) { fprintf(stderr, "open failed\n"); return 1; }
		if (p->start) p->start(st);
		// an encoder delay (api 6, encode_delay) compensated as tcd does: its first
		// frames dropped, silence after the last input until every frame is out
		const size_t delay = enc && p->api >= 6 && p->encode_delay ? p->encode_delay(c) : 0;
		static const int16_t silence[160] = {};
		std::vector<uint8_t> f(fsize);
		for (size_t i = 0; i < frames + delay; i++) {
			int r;
			if (enc) {
				r = p->encode(st, i < frames ? reinterpret_cast<const int16_t *>(&in[i * inUnit]) : silence, f.data());
				if (i >= delay)
					memcpy(&out[(i - delay) * fsize], f.data(), fsize);
			} else
				r = p->decode(st, &in[i * fsize], reinterpret_cast<int16_t *>(&out[i * 320]));
			if (r) { fprintf(stderr, "frame %zu failed\n", i); return 1; }
		}
		if (p->stop) p->stop(st);
		p->close(st);
	}
	writeAll(argv[4], out.data(), out.size());
	return 0;
}
