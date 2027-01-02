#pragma once

// CodecPlugins -- the software vocoders: tcd's own (BuiltinCodecs.h) and those
// of the CodecPlugin lines in tcd.ini, see CodecPlugin.h
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <algorithm>
#include <chrono>
#include <map>
#include <memory>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "CodecPlugin.h"
#include "ModuleIndex.h"

// the locks of a plugin, shared by its codecs. A stream's states belong to its
// module, and so do their lock and their map (CSoftCodec): the modules' workers
// (Controller.h) code in parallel. A plugin without TCD_PLUGIN_CONCURRENT is
// called by one of them at a time (plugin)
struct SPluginLocks
{
	static constexpr int kShards = kModuleSlots;
	static int Shard(uint32_t key) { return ModuleSlotOfKey(key); }
	std::mutex module[kShards];
	std::mutex plugin;
	bool concurrent = false;
};

// one codec of one plugin, with a state per stream
class CSoftCodec
{
public:
	CSoftCodec(const tcd_codec_plugin *plugin, uint32_t codec, std::shared_ptr<SPluginLocks> locks, bool builtin)
		: m_Plugin(plugin), m_Codec(codec), m_Locks(locks), m_Builtin(builtin),
		  m_Delay(plugin->api >= 6 && plugin->encode_delay && (codec & (TCD_CODEC_DSTAR | TCD_CODEC_DMR | TCD_CODEC_P25)) ? std::min<uint32_t>(plugin->encode_delay(codec), kMaxDelay) : 0) {}
	~CSoftCodec();

	const char *GetName(void) const { return m_Plugin->name; }
	const tcd_codec_plugin *GetPlugin(void) const { return m_Plugin; }
	uint32_t GetCodec(void) const { return m_Codec; }
	// tcd's own vocoder (OP25, Codec2), not a plugin of a CodecPlugin line
	bool IsBuiltin(void) const { return m_Builtin; }
	// false on an error of the plugin; the frame has the size of the codec.
	// sequence and last of the packet: where a transmission begins and ends
	// suppress: with the encoder's own noise suppression (HasNoiseSuppression)
	bool Encode(uint32_t stream, uint32_t sequence, bool last, const int16_t *pcm, uint8_t *frame, bool suppress = false);
	// api 7: the encoder can suppress the noise of an analog source itself
	bool HasNoiseSuppression(void) const { return m_Plugin->api >= 7 && m_Plugin->suppress_noise && (m_Plugin->noise_codecs & m_Codec); }
	// api 6: the frames the plugin's encoder lags its input by (encode_delay), 0 for
	// none; D-Star, DMR and P25 only, other codecs have none
	static constexpr uint32_t kMaxDelay = 8;
	static constexpr uint32_t kMaxDelayedFrame = 11;	// bytes, P25's
	// the bytes of a frame of a codec that can have a Delay
	uint32_t DelayedFrameBytes(void) const { return m_Codec == TCD_CODEC_P25 ? 11 : 9; }
	uint32_t Delay(void) const { return m_Delay; }
	// Encode for a codec with a Delay: writes the frames that came out of the
	// encoder at this call into frames (room for Delay() + 1 frames of
	// DelayedFrameBytes()), oldest first, and returns their count: none while
	// the delay fills, one per call after, and at the last frame the frames still in the encoder too (it is
	// fed silence for them). A frame the plugin failed on is all zero bytes.
	// restarted: the state began a transmission here, so the frames still owed
	// for frames before this one will not come
	int EncodeDelayed(uint32_t stream, uint32_t sequence, bool last, const int16_t *pcm, uint8_t *frames, bool &restarted, bool suppress = false);
	// info, when not nullptr, gets how the frame was decoded (a plugin before
	// api 3 reports nothing: errors 0, no flags)
	// hold: a last frame does not stop the state yet, Transcode still needs it
	// (End ends it after)
	bool Decode(uint32_t stream, uint32_t sequence, bool last, const uint8_t *frame, int16_t *pcm, tcd_frame_info *info = nullptr, bool hold = false);
	// the transmission of a stream ended after a frame that did not reach this
	// codec (M17 1600 decodes the first packet of a payload, urfd marks the
	// second as the last): stop its state
	void End(uint32_t stream, bool encode);
	// api 4: the frame this codec's decoder state of the stream just decoded,
	// coded by the plugin's codec `to` (another codec of the same plugin) from
	// the frame itself, the level changed by gain_db; false when the plugin
	// cannot (CanTranscode) or fails, or the transmission is not on the direct
	// path (it takes one only from its first frame on, and keeps it only while
	// every frame comes here: after a frame that did not, or a failure, the rest
	// goes the audio path). sequence and last as for Encode
	bool HasTranscode(void) const { return m_Plugin->api >= 4 && m_Plugin->transcode; }
	bool SamePlugin(const CSoftCodec *other) const { return other && other->m_Plugin == m_Plugin; }
	bool CanTranscode(const CSoftCodec *to) const { return SamePlugin(to) && HasTranscode() && to->m_Codec != m_Codec; }
	bool Transcode(uint32_t stream, uint32_t sequence, bool last, CSoftCodec *to, float gain_db, uint8_t *frame);
	// a frame of the stream not given to Transcode for `to` (not decoded, Transcode
	// switched to audio): a transmission on the direct path leaves it for its rest,
	// stopped at its last frame. Transcode also sees a frame missing by its
	// sequence, this tells it at the frame itself
	void LeaveDirect(uint32_t stream, bool last, CSoftCodec *to);
	// the streams it codes right now (a frame in the last 2 s)
	int Streams(void);
	// closes the states quiet for STATE_TIMEOUT (once a second, the reflector thread):
	// a module's states are otherwise only made room for when it gets a new stream
	void Purge(void);
	// urfd counts the frames of a transmission from 0: frame 0, or a lower count
	// than the last on the same stream id, is a new transmission (the last frame
	// of the one before got lost). tcd's own vocoders tell transmissions apart the same way
	static bool NewTransmission(uint32_t last_sequence, uint32_t sequence) { return sequence == 0 || sequence < last_sequence; }
	// its entry in g_Stats.sw, -1 for none
	int stats = -1;

private:
	// running: between the plugin's start and stop; sequence: of the last frame;
	// start: which start of this codec's states it is at (m_Starts);
	// of a direct state: use, whether its transmission is on the direct path
	// (kTranscode) or left it for the audio path (kAudio), and source, the start
	// of the decoder's state it codes from (another start there: a new transmission)
	enum EUse : uint8_t { kUnused, kTranscode, kAudio };
	// pending: frames given to a delayed encoder (Delay) whose output is still to come
	// suppress: the encoder's noise suppression is on (api 7)
	struct SState { void *state; std::chrono::steady_clock::time_point last_used; uint32_t sequence; bool running; EUse use; uint64_t start; uint64_t source; uint32_t pending; bool suppress; };
	// a state per stream and direction: decoding and encoding the same stream each
	// begin and end on their own, a start resets the plugin's state
	// stream: CTranscoderPacket::GetStreamKey, the module above the stream id (bits 16-23)
	static uint32_t Key(uint32_t stream, bool encode) { return (encode ? 0x80000000u : 0u) | stream; }
	// the target's encoder state for Transcode from codec `from` (TCD_CODEC_*, bits
	// 24-28): one of its own besides Encode's (a shared one made Encode start
	// afresh at nearly every frame, tcd 0.22.5); both are the module worker's,
	// under the module's lock
	static uint32_t DirectKey(uint32_t stream, uint32_t from) { return 0x40000000u | (from << 24) | stream; }
	// the states of one module's streams: a stream's keys all have its module
	struct SShard
	{
		std::unordered_map<uint32_t, SState> states;	// by Key()
		std::unordered_set<uint32_t> failed;	// the keys whose open failed, logged once
		uint64_t starts = 0;	// the starts of its states so far
		int streams = 0;	// Streams' count at its last look (the reflector thread's)
	};
	// the module's lock, and the plugin's before it when it is not
	// TCD_PLUGIN_CONCURRENT: a worker waiting for the plugin holds no module lock
	// meanwhile (Streams takes the module locks only)
	class CLock
	{
	public:
		CLock(SPluginLocks &locks, int shard) : m_Module(locks.module[shard]), m_Plugin(locks.concurrent ? nullptr : &locks.plugin) { if (m_Plugin) m_Plugin->lock(); m_Module.lock(); }
		~CLock() { m_Module.unlock(); if (m_Plugin) m_Plugin->unlock(); }
		CLock(const CLock &) = delete;
		CLock &operator=(const CLock &) = delete;
	private:
		std::mutex &m_Module;
		std::mutex *m_Plugin;
	};
	SState *State(SShard &shard, uint32_t key, uint32_t sequence);	// with the shard's CLock held; started
	void Suppress(SState *s, bool on);	// before the frame, with the shard's CLock held
	void Stop(SState *s, bool last);	// after the frame, with the shard's CLock held

	const tcd_codec_plugin *m_Plugin;
	uint32_t m_Codec;
	std::shared_ptr<SPluginLocks> m_Locks;	// the plugin's, for all its codecs
	bool m_Builtin;
	uint32_t m_Delay;
	SShard m_Shards[SPluginLocks::kShards];	// by SPluginLocks::Shard of the key
};

class CCodecPlugins
{
public:
	~CCodecPlugins();

	// tcd's own vocoders first, then the shared objects, which get the lines of
	// tcd.ini tcd does not know (key, value); true on an error. Lines no plugin
	// takes are warned about. choices: the name CodecP25 and CodecM17 give, by
	// TCD_CODEC_P25 and TCD_CODEC_M17: tcd's own for the codec is left out only
	// when not named in paths and a plugin that does it is chosen there.
	bool Load(const std::vector<std::string> &paths, const std::vector<std::pair<std::string, std::string>> &options, const std::map<uint32_t, std::string> &choices);
	// the software codec for a TCD_CODEC_*: of the plugin with that name, or
	// without a name of the first plugin that has it; nullptr when there is none
	CSoftCodec *Get(uint32_t codec, const std::string &name = std::string());
	// every plugin's software codec for a TCD_CODEC_*: tcd's own first, then in the order of the CodecPlugin lines
	std::vector<CSoftCodec *> All(uint32_t codec);
	// CSoftCodec::Purge of every codec
	void Purge(void);

private:
	// handle: nullptr for tcd's own
	struct SLoaded { std::string path; void *handle; const tcd_codec_plugin *plugin; bool ready; std::shared_ptr<SPluginLocks> locks; };
	std::vector<SLoaded> m_Loaded;
	std::vector<CSoftCodec *> m_Codecs;	// made by Get, one per plugin and codec
	std::mutex m_CodecsMutex;	// m_Codecs: Get (a worker may make one late) and Purge (the reflector thread)
	CSoftCodec *GetLocked(uint32_t codec, const std::string &name);
};

extern CCodecPlugins g_Codecs;
