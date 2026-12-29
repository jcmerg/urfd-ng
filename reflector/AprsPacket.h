#pragma once

// AprsPacket -- the APRS-IS lines urfd sends, as plain formatting without state
//
// Copyright (C) 2026 Jens-Christian Merg (DL4JC)
// Licensed under the GNU General Public License v3 or later

#include <ctime>
#include <optional>
#include <string>

// urfd's software id: the destination of the packets it builds
#define APRS_TOCALL "APURFD"
// the longest comment of a position or an object
#define APRS_COMMENT_LEN 43

// "DDMM.mmN" and "DDDMM.mmE"; level 1 to 4 blanks that many digits from the right
// (APRS position ambiguity: 0.1', 1', 10', 1 degree)
std::string AprsLat(double lat, unsigned level);
std::string AprsLon(double lon, unsigned level);

// "N0CALL" -> "N0CALL-10" (ssid 10), "N0CALL-7" stays; "" when it is no APRS source:
// 1 to 6 letters and digits, at least one of each, SSID 0 to 15 (0 adds none)
std::string AprsSource(const std::string &callsign, unsigned ssid);

// "SRC>APURFD,TCPIP*:!" lat "/" lon "[" comment, the comment cut to 43 characters
std::string AprsPosition(const std::string &src, double lat, double lon, unsigned level, const std::string &comment);

// what stands before the text in a comment: "CSE/SPD" (degrees, knots; an unknown course is 000)
// and "/A=" (feet), each when it is known; from metres per second and metres
std::string AprsMotion(std::optional<double> speed, std::optional<unsigned> course, std::optional<double> altitude);
// the latitude or longitude as a packet has it: at level 0 to a hundredth of a minute, else the
// middle of the field that is left
double AprsSent(double v, unsigned level);

// a radio's own packet "CALL>DEST,ANY,PATH:info" as "CALL>DEST,TCPIP*:info"; "" when malformed
std::string AprsPassThrough(const std::string &gpsa);

// the object 'name' (padded to 9) from 'src', alive, stamped DDHHMM in UTC from 'now':
// "SRC>APURFD,TCPIP*:;" name "*" DDHHMM "z" lat "\" lon "&" comment
std::string AprsObject(const std::string &src, const std::string &name, time_t now, double lat, double lon, const std::string &comment);
