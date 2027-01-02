#pragma once

// TcdStats — real-time metrics for monitoring (web dashboard + tcdmon)
// Updated by audio pipeline threads, read by MonitorServer.
// Uses atomics for lock-free access from monitor thread.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>
#include <unordered_map>
#include <mutex>

#include "ModuleIndex.h"

#include "TCPacketDef.h"
#include "CodecChoice.h"

struct ModuleStats
{
	// Audio levels in dBFS (updated per 20ms frame)
	std::atomic<float> rms_in{-100.0f};     // before AGC
	std::atomic<float> peak_in{-100.0f};
	std::atomic<float> rms_out{-100.0f};     // after AGC
	std::atomic<float> peak_out{-100.0f};

	// AGC state
	std::atomic<float> agc_gain_db{0.0f};    // current gain in dB
	std::atomic<bool>  agc_gate{false};       // noise gate active (with hysteresis)
	std::atomic<int>   agc_gate_count{0};     // consecutive gate frames (for hysteresis)

	// Stream info
	std::atomic<uint16_t> stream_id{0};
	std::atomic<uint8_t>  codec_in{0};        // ECodecType cast
	std::atomic<uint8_t>  codec_out{0};       // the one codec a private call is coded to, none for a module
	std::atomic<uint8_t>  last_codec{0};      // codec_in of the last stream, kept while idle
	std::atomic<uint8_t>  direct{0};          // TCD_CODEC_* bits: the codecs made from the stream's frames directly, not from its audio
	std::atomic<int>      lane{-1};           // balance: the module's last lane (index into CTcdStats::lanes), -1 for none

	// Packet counters
	std::atomic<uint32_t> packets_in{0};      // from reflector
	std::atomic<uint32_t> packets_out{0};     // to reflector

	// Timing
	std::atomic<float> last_activity{0.0f};   // seconds since last packet (0 = active)

	// the link to the reflector for this module; a standby module (StandbyModules) has
	// one only while no other tcd has the module
	std::atomic<bool> linked{false};
	bool standby = false;                     // set once at start
};

struct DeviceStats
{
	static constexpr int MAX_CHANNELS = 3;
	std::string serial;
	std::string type;       // "DV3000" or "DV3003"
	std::string role;       // "dstar", "dmr", "mixed"
	std::atomic<unsigned int> buf_depth{0};
	std::atomic<uint32_t> errors{0};	// answers lost on the serial line (DVSIDevice LostAnswer)
	std::atomic<bool> online{false};
	// phase out from the monitor: want_out asks for it; phase 0 in service, 1 taking
	// no new streams (its own still run), 2 closed, can be unplugged. can_out: a codec
	// plugin does its codecs, so it may go (set once at start)
	std::atomic<bool> want_out{false};
	std::atomic<int> phase{0};
	std::atomic<bool> can_out{false};
	// the AMBE frames of the device's streams, checked by their FEC (AmbeFrameCheck.h)
	// as the codec plugins report theirs: frames decoded and encoded, decoded frames
	// whose FEC corrected bits, decoded frames with an uncorrectable first partition
	// (the device repeats its last frame for them), and encoded frames that fail
	// their own FEC (a device that gives no AMBE frames)
	std::atomic<uint32_t> decodes{0}, encodes{0}, error_frames{0}, uncorrectable{0}, bad_out{0};
	// Per-channel activity: module letter + timestamp (ms since epoch)
	std::atomic<char> ch_module[MAX_CHANNELS] = {' ', ' ', ' '};
	std::atomic<uint64_t> ch_last_ms[MAX_CHANNELS] = {0, 0, 0};
	// what each channel codes (-1 none, 0 D-Star, 1 DMR) and its place among that
	// codec's channels (fixed: the module of that place in DeviceModules has it); set once
	// at start, before the monitor runs (InitVocoders), so not atomic
	int8_t ch_mode[MAX_CHANNELS] = {-1, -1, -1};
	int8_t ch_place[MAX_CHANNELS] = {-1, -1, -1};
};

// a codec of a codec plugin (CodecPlugin.h), or one of tcd's own vocoders (OP25, Codec2)
struct SwVocoderStats
{
	std::string name, codec;                  // the plugin's and "dstar"/"dmr"/"p25" ("m17" for Codec2), set once before the monitor starts
	bool builtin{false};                      // tcd's own vocoder, not a plugin
	std::atomic<uint32_t> encodes{0};        // total encode calls
	std::atomic<uint32_t> decodes{0};        // total decode calls
	std::atomic<uint32_t> transcodes{0};     // frames coded from another codec's frame (plugin api 4), not from audio
	// how the decoded frames came out, from plugins of codec api 3 (0 otherwise)
	std::atomic<uint32_t> error_frames{0};   // frames with bit errors the FEC corrected
	std::atomic<uint32_t> repeats{0};        // frames played as a repeat of the last good one
	std::atomic<uint32_t> mutes{0};          // frames muted for errors or repeats
	std::atomic<int> cached_streams{0};      // streams with a vocoder state
	std::atomic<char> active_module{' '};    // last active module
	std::atomic<uint64_t> last_active_ms{0}; // timestamp of last operation
	std::atomic<uint64_t> module_ms[kModuleSlots] = {}; // per module (ModuleSlot): its last operation
};

// a module worker (Controller.h), for the monitor: its modules, the share of a
// CPU core it worked in the last second, and the longest a job (a packet from
// the reflector, an AMBE device's answer) waited in its queue then
struct WorkerStats
{
	std::string modules;	// codes (ModuleMap.h), set once at start
	std::atomic<float> busy_pct{0.0f};
	std::atomic<float> wait_ms{0.0f};
};

struct ReflectorStats
{
	std::atomic<bool> connected{false};
	std::atomic<uint32_t> packets_rx{0};
	std::atomic<uint32_t> packets_tx{0};
};

// one reflector of tcd.ini (a Reflector line, or today's keys without a name):
// set once at start, but connected: its modules linked now. Both count the
// regular modules only (Modules): a standby module is held by another tcd normally
struct ReflectorLinkStats
{
	std::string name, address;
	int modules{0};
	std::atomic<int> connected{0};
};

class CTcdStats
{
public:
	static constexpr int MAX_MODULES = kMaxModules;
	static constexpr int MAX_DEVICES = 16;	// boards of four DV3003 chips, more than one

	ModuleStats    modules[MAX_MODULES];    // indexed by ModuleSlot
	DeviceStats    devices[MAX_DEVICES];
	static constexpr int MAX_SW = 16;
	SwVocoderStats sw[MAX_SW];              // the codecs of the codec plugins and tcd's own vocoders
	int            num_sw{0};
	// per vocoder choice (CodecChoice.h), what may do it: "dvsi" (a device) or tcd's
	// own vocoder ("op25", "codec2", when loaded), then the codec plugins' names. Set once at
	// start; config.codec_choice is the one new streams get
	std::vector<std::string> codec_options[kNumChoices];
	std::atomic<bool> transcode_available{false};	// a codec plugin with transcode (API 4) for two of D-Star, DMR, P25
	std::atomic<bool> pool_available{false};	// AMBE channels, so DeviceChannels means something
	std::atomic<bool> balance_available{false};	// and a codec plugin with D-Star and DMR, so balance has lanes to go round
	// DeviceChannels = balance: the lanes new streams go round, an AMBE pair or a codec
	// plugin (name: its channels or plugin; label: "DV3003/1/1+2" or the plugin, shown by
	// an older tcdmon and for a pair without cells; set at
	// start); streams: taken so far, module: the one on it or keeping it, ' ' for
	// none; per_min: the streams taken in each minute of the last hour (Count
	// under hw_mux, LastHour from the monitor)
	static constexpr int MAX_LANES = 40;
	struct LaneStats
	{
		std::string name, label, detail;	// detail: a pair's devices by serial
		std::string cells;			// a pair's channels as JSON, [[device, channel, 0 D-Star | 1 DMR], ...] (device: in devices)
		bool pair = false;			// an AMBE pair, not a plugin
		std::atomic<bool> out{false};		// a pair that takes no new stream (PairTakes)
		std::atomic<int> soft{0};		// a pair's modes in a plugin: 1 D-Star, 2 DMR
		std::atomic<uint32_t> streams{0};
		std::atomic<char> module{' '};
		// per minute slot: the minute << 24 | the streams in it, written and read whole
		std::atomic<uint64_t> per_min[60] {};
		void Count(int64_t minute)
		{
			auto &slot = per_min[minute % 60];
			const uint64_t v = slot.load(std::memory_order_relaxed);
			const uint64_t mine = uint64_t(minute) << 24;
			slot.store((v >> 24) == uint64_t(minute) && (v & 0xFFFFFF) < 0xFFFFFF ? v + 1 : (v >> 24) == uint64_t(minute) ? v : mine | 1, std::memory_order_relaxed);
			streams.fetch_add(1, std::memory_order_relaxed);
		}
		uint32_t LastHour(int64_t minute) const
		{
			uint32_t n = 0;
			for (const auto &slot : per_min)
			{
				const uint64_t v = slot.load(std::memory_order_relaxed);
				const int64_t m = int64_t(v >> 24);
				if (v && m > minute - 60 && m <= minute)
					n += uint32_t(v & 0xFFFFFF);
			}
			return n;
		}
	};
	// the minute LaneStats count in
	static int64_t LaneMinute() { return std::chrono::duration_cast<std::chrono::minutes>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
	LaneStats lanes[MAX_LANES];
	int num_lanes{0};
	// the hardware (AMBE) channels of D-Star and DMR (kChoiceDStar, kChoiceDMR):
	// in service, and of them in use by a stream
	std::atomic<int> hw_total[kNumChoices] {}, hw_busy[kNumChoices] {};
	int            num_devices{0};
	static constexpr int MAX_WORKERS = kMaxModules;	// a worker per module at most
	WorkerStats    workers[MAX_WORKERS];
	std::atomic<int> num_workers{0};	// set once the workers run
	ReflectorStats reflector;
	static constexpr int MAX_REFLECTORS = kMaxModules;	// a reflector has a module at least
	ReflectorLinkStats reflectors[MAX_REFLECTORS];
	int num_reflectors{0};	// set once at start

	// Configuration (readable by monitor, writable by REST)
	struct Config
	{
		std::atomic<bool>  agc_enabled{false};
		std::atomic<float> agc_target{-16.0f};
		std::atomic<float> agc_attack{50.0f};
		std::atomic<float> agc_release{500.0f};
		std::atomic<float> agc_maxgain_down{24.0f};
		std::atomic<float> agc_digital_noisegate{-55.0f};
		std::atomic<float> agc_digital_maxgain_up{30.0f};
		std::atomic<float> agc_digital_gatefloor{0.0f};
		std::atomic<float> agc_analog_noisegate{-40.0f};
		std::atomic<float> agc_analog_maxgain_up{12.0f};
		std::atomic<float> agc_analog_gatefloor{0.0f};
		std::atomic<float> agc_analog_noisesuppress{-10.0f};
		std::atomic<int>   agc_analog_noisefilter{1};	// CConfigure::ENoiseFilter
		std::atomic<int>   gain_dstar_in{0};
		std::atomic<int>   gain_dstar_out{0};
		std::atomic<int>   gain_dmr_in{0};
		std::atomic<int>   gain_dmr_out{0};
		std::atomic<int>   outgain_dstar{0};
		std::atomic<int>   outgain_dmr{0};
		std::atomic<int>   outgain_dmr_bitstream{-6};   // dB of OutputGainDMR through b2 for non-DMR sources
		std::atomic<int>   outgain_ysf{0};              // OutputGainYSF, read through OutgainYsf(): the reflector moves the DN frames to YSF by its difference to outgain_dmr
		std::atomic<bool>  outgain_ysf_follows{true};   // no OutputGainYSF yet (tcd.ini, the monitor): it goes with outgain_dmr
		std::atomic<int>   outgain_dstar_bitstream{0};  // dB of OutputGainDStar through b2 for non-D-Star sources
		std::atomic<int>   outgain_usrp{0};
		std::atomic<int>   outgain_imbe{0};
		std::atomic<int>   outgain_m17{0};
		// X -> X (DmrGainMode .. USRPGainMode), by CConfigure::ESameMode: on or off
		std::atomic<bool>  same_mode[5] { {true}, {true}, {true}, {true}, {true} };
		std::atomic<int>   codec_choice[kNumChoices]{};   // index into codec_options
		std::atomic<int>   monitor_view{0};    // 0 auto, 1 cards, 2 compact
		std::atomic<bool>  transcode_direct{true}; // Transcode: direct (true) or audio, for the frames from now on
		std::atomic<int>   device_pool{0};     // DeviceChannels: 0 fixed, 1 pool, 2 balance, for the streams that start from now on
		std::atomic<int>   device_sticky{10};  // DeviceSticky: seconds a module keeps its lane (balance)
		std::atomic<bool>  private_devices{false};	// PrivateDevices: private channels may take AMBE channels too, for the streams that start from now on
		std::atomic<int>   device_compand{0};  // DeviceCompand: 0 linear, 1 µ-law, 3 A-law; a device takes it when it is opened again
	} config;

	// YSF DN's output gain in effect: its own, or DMR's while it has none
	int OutgainYsf(void) const { return config.outgain_ysf_follows.load(std::memory_order_relaxed) ? config.outgain_dmr.load(std::memory_order_relaxed) : config.outgain_ysf.load(std::memory_order_relaxed); }

	// the modules and private channels as codes (ModuleMap.h: the letters with one reflector), set at startup;
	// shown by g_Modules.Label
	std::string module_codes;

	// DeviceModules: a module's place in the order the fixed AMBE channels are dealt
	// out (channel i to the module of place i), 255 for a module tcd does not have;
	// for the streams that start from now on
	// by ModuleSlot (a letter, or a code of several reflectors); kModuleOther stays 255
	uint8_t device_rank[kModuleSlots] = {};	// under device_rank_mx
	mutable std::mutex device_rank_mx;
	// the modules of mods (CConfigure::GetTCMods; with the private channels GetAllMods) in that order
	std::string DeviceOrder(std::string mods) const
	{
		std::lock_guard<std::mutex> lock(device_rank_mx);
		auto rank = [this](char m) { return ModuleSlot(m) == kModuleOther ? uint8_t(255) : device_rank[ModuleSlot(m)]; };
		std::stable_sort(mods.begin(), mods.end(), [&](char a, char b) { return rank(a) < rank(b); });
		return mods;
	}
	// first: the modules that come first; the others of mods follow in their order
	void SetDeviceOrder(const std::string &first, const std::string &mods)
	{
		std::string order;
		for (const std::string *s : { &first, &mods })
			for (char m : *s)
				if (std::string::npos != mods.find(m) && std::string::npos == order.find(m))
					order += m;
		// all at once: a stream that starts meanwhile sees the old order or the new one
		std::lock_guard<std::mutex> lock(device_rank_mx);
		for (auto &r : device_rank)
			r = 255;
		for (size_t place = 0; place < order.size(); place++)
			if (ModuleSlot(order[place]) != kModuleOther)
				device_rank[ModuleSlot(order[place])] = uint8_t(place);
	}
	unsigned Rank(char m) const
	{
		if (ModuleSlot(m) == kModuleOther)
			return 255u;
		std::lock_guard<std::mutex> lock(device_rank_mx);
		return device_rank[ModuleSlot(m)];
	}

	// Helper: compute dBFS from PCM samples
	static void MeasureLevels(const int16_t *samples, int count, float &rms_dbfs, float &peak_dbfs)
	{
		float sumSq = 0.0f;
		float peak = 0.0f;
		for (int i = 0; i < count; i++)
		{
			float s = (float)samples[i];
			sumSq += s * s;
			float a = fabsf(s);
			if (a > peak) peak = a;
		}
		float rms = sqrtf(sumSq / count);
		rms_dbfs  = (rms  > 0.0f) ? 20.0f * log10f(rms  / 32767.0f) : -100.0f;
		peak_dbfs = (peak > 0.0f) ? 20.0f * log10f(peak / 32767.0f) : -100.0f;
	}

	// Update pre-AGC levels for a module
	void UpdateLevelsIn(char module, const int16_t *samples, int count)
	{
		const int idx = ModuleSlot(module);
		if (idx == kModuleOther) return;
		float rms, peak;
		MeasureLevels(samples, count, rms, peak);
		modules[idx].rms_in.store(rms, std::memory_order_relaxed);
		modules[idx].peak_in.store(peak, std::memory_order_relaxed);
	}

	// Update post-AGC levels for a module
	void UpdateLevelsOut(char module, const int16_t *samples, int count)
	{
		const int idx = ModuleSlot(module);
		if (idx == kModuleOther) return;
		float rms, peak;
		MeasureLevels(samples, count, rms, peak);
		modules[idx].rms_out.store(rms, std::memory_order_relaxed);
		modules[idx].peak_out.store(peak, std::memory_order_relaxed);
	}

	// Update AGC state for a module (gate with hysteresis: 5 consecutive frames = ~100ms)
	void UpdateAGC(char module, float gain_db, bool gate)
	{
		const int idx = ModuleSlot(module);
		if (idx == kModuleOther) return;
		modules[idx].agc_gain_db.store(gain_db, std::memory_order_relaxed);
		if (gate)
		{
			int cnt = modules[idx].agc_gate_count.fetch_add(1, std::memory_order_relaxed) + 1;
			modules[idx].agc_gate.store(cnt >= 5, std::memory_order_relaxed);  // ~100ms of silence
		}
		else
		{
			modules[idx].agc_gate_count.store(0, std::memory_order_relaxed);
			modules[idx].agc_gate.store(false, std::memory_order_relaxed);
		}
	}

	// Record incoming packet
	void PacketIn(char module, uint16_t sid, ECodecType codec, ECodecType out)
	{
		const int idx = ModuleSlot(module);
		if (idx == kModuleOther) return;
		modules[idx].packets_in.fetch_add(1, std::memory_order_relaxed);
		if (modules[idx].stream_id.exchange(sid, std::memory_order_relaxed) != sid)
			modules[idx].direct.store(0, std::memory_order_relaxed);	// a new stream: no direct targets until its decoder says
		modules[idx].codec_in.store((uint8_t)codec, std::memory_order_relaxed);
		modules[idx].codec_out.store((uint8_t)out, std::memory_order_relaxed);
		modules[idx].last_codec.store((uint8_t)codec, std::memory_order_relaxed);
		modules[idx].last_activity.store(0.0f, std::memory_order_relaxed);
	}

	// Record outgoing packet
	void PacketOut(char module)
	{
		const int idx = ModuleSlot(module);
		if (idx == kModuleOther) return;
		modules[idx].packets_out.fetch_add(1, std::memory_order_relaxed);
	}
};

// Global instance
extern CTcdStats g_Stats;
