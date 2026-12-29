#pragma once

// DmrData -- packet data of DMR (ETSI TS 102 361-1): bursts to a message and back
//
// Copyright (C) 2026
// Licensed under the GNU General Public License v3 or later

#include <cstddef>
#include <cstdint>
#include <vector>

// more user data than this is neither read nor sent
constexpr size_t kDmrMaxData = 1500;

// What a response says (SDmrMessage::response): class, type and status (ETSI TS 102 361-1,
// 8.2.2.3; TS 102 361-3, table 5.7). In the low three bits stands the packet number N(S)
// it answers, with kDmrNackSequence the last one that was received: the next is expected
constexpr uint8_t kDmrResponseMask = 0xF8;	// without the number
constexpr uint8_t kDmrAck          = 0x08;	// received
constexpr uint8_t kDmrNackCrc      = 0x48;	// damaged: the whole packet again
constexpr uint8_t kDmrNackFinal    = 0x60;	// cannot be delivered
constexpr uint8_t kDmrNackSequence = 0x68;	// another packet number expected
constexpr uint8_t kDmrNackRefused  = 0x70;	// not allowed
constexpr uint8_t kDmrAckSelective = 0x80;	// some blocks again: data has a flag for each, bit k % 8 of byte k / 8, 0: again

enum class EDmrDataError
{
	none,			// the message is complete and its CRCs are good
	incomplete,		// blocks are missing (so far)
	crc,			// a header or a block is damaged
	tooLong,		// more than kDmrMaxData
	manufacturer,	// a manufacturer's second header says how to read it: most often encrypted, but not always
	unsupported		// to a talkgroup instead of a station or the other way round, or a packet format that is not read
};

struct SDmrBurst
{
	uint8_t dataType;	// DMR_DT_*
	uint8_t data[33];
};

struct SDmrMessage
{
	uint32_t src = 0, dst = 0;
	uint8_t sap = 0;			// service access point: 3 UDP/IP with a compressed header, 4 IP, 10 short data
	bool group = false;			// dst is a talkgroup: nobody responds
	bool confirmed = false;		// confirmed data: its blocks are numbered, each with a CRC
	bool wantsAck = false;		// the sender waits for a response
	uint8_t ns = 0;				// confirmed: the packet number N(S), 0 to 7
	uint8_t rate = 0;			// data type of the blocks; to send, 0: the one radios take, 3/4 confirmed and 1/2 unconfirmed
	std::vector<uint8_t> data;	// without padding and CRC

	// only of received ones, not looked at to send
	uint8_t dpf = 0;			// data packet format: 1 response, 2 unconfirmed, 3 confirmed, 13 defined short data
	uint8_t response = 0;		// DPF 1: what it says, see above
	uint8_t shortFormat = 0;	// DPF 13: the format of the data (DD format)
	uint8_t padBits = 0;		// DPF 13: unused bits in the last byte, 0 to 7

	bool IsResponse() const { return 1 == dpf; }
	// the receiver has packet ns
	bool Acknowledges(uint8_t n) const { return IsResponse() && response == (kDmrAck | (n & 7)); }
};

// Puts one message together. Feed it the data bursts of one sender in the order they come
class CDmrDataAssembler
{
public:
	// group: reads those to a talkgroup, else those to a station
	explicit CDmrDataAssembler(bool group = false) : m_Group(group) {}
	// true: this burst ended the message, see Error(). When the last block is lost no burst ends
	// it: on a pause Error() is still incomplete, that is the end. A header begins a new message
	// and replaces an incomplete one without a word: look at Error() and Get() before a header goes in
	bool Add(uint8_t dataType, const uint8_t burst[33]);
	EDmrDataError Error() const { return m_Error; }
	// data only without an error; the other fields as soon as the header is there
	const SDmrMessage &Get() const { return m_Msg; }

private:
	bool Header(const uint8_t *burst);
	bool Block(const uint8_t *burst);
	bool End(EDmrDataError error);
	bool Finish();

	bool m_Group;
	SDmrMessage m_Msg;
	EDmrDataError m_Error = EDmrDataError::incomplete;
	bool m_Collecting = false;
	size_t m_Total = 0, m_Pad = 0;		// blocks and pad bytes as the header has them
	size_t m_Good = 0, m_Damaged = 0;	// blocks received
	std::vector<bool> m_Have;
	std::vector<uint8_t> m_Data;		// of the blocks, until all are there
};

// The message as bursts with sync and slot type: preambles (a radio needs about 16 to wake up),
// header, blocks. Empty when it does not fit (kDmrMaxData, 127 blocks, 24 bit IDs)
std::vector<SDmrBurst> EncodeDmrMessage(const SDmrMessage &msg, uint8_t colourCode, uint8_t preambles);

// The response to a received message, kDmrAck or kDmrNackCrc
std::vector<SDmrBurst> EncodeDmrResponse(const SDmrMessage &received, uint8_t code, uint8_t colourCode, uint8_t preambles);

// the codes of the blocks, here for their tests
uint16_t DmrCrc9(const uint8_t *data, size_t length, uint8_t serial);	// without the mask of the rate
uint32_t DmrCrc32(const uint8_t *data, size_t length);					// of an even number of bytes
void DmrEncodeTrellis(const uint8_t block[18], uint8_t burst[33]);
void DmrDecodeTrellis(const uint8_t burst[33], uint8_t block[18]);
