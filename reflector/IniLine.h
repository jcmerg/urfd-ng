// urfd -- The universal reflector
// Copyright © 2026 Jens-Christian Merg, DL4JC
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#pragma once

#include <cctype>
#include <string>

// What urfd.ini and tcd.ini have in common; urfd and tcd have to read a password alike

// a value without the comment after it and the spaces around it: a '#' starts a comment at the
// beginning or with a space before or after it, any other one belongs to the value (kept: there is one)
inline std::string IniValueOf(const std::string &text, bool *kept = nullptr)
{
	auto space = [&](size_t i) { return std::isspace((unsigned char)text[i]) != 0; };
	size_t begin = 0;
	while (begin < text.size() && space(begin))
		begin++;
	size_t end = begin;
	bool inner = false;
	for (; end < text.size(); end++)
	{
		if ('#' != text[end])
			continue;
		if (end == begin || space(end - 1) || (end + 1 < text.size() && space(end + 1)))
			break;
		inner = true;
	}
	while (end > begin && space(end - 1))
		end--;
	if (kept)
		*kept = inner;
	return text.substr(begin, end - begin);
}

// true, yes, on or 1 (and whatever starts with t or 1), false, no, off or 0; known is false for
// anything else, which is false
inline bool IniBool(const std::string &value, bool *known = nullptr)
{
	std::string v(value);
	for (auto &c : v)
		c = char(std::tolower((unsigned char)c));
	const bool yes = !v.empty() && ('t' == v[0] || '1' == v[0] || "yes" == v || "y" == v || "on" == v);
	if (known)
		*known = yes || "0" == v || "no" == v || "n" == v || "off" == v || (!v.empty() && 'f' == v[0]);
	return yes;
}

// the byte order mark some editors put before the first line
inline void DropBom(std::string &line)
{
	if (0 == line.compare(0, 3, "\xef\xbb\xbf"))
		line.erase(0, 3);
}
