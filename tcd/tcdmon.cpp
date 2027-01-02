// tcdmon — ncurses monitoring tool for tcd transcoder
// Connects to tcd stats socket (TCP), displays live audio levels,
// AGC state, device status. Works over SSH.
//
// Usage: tcdmon [host] [port]
//        Default: 127.0.0.1 8081

#include <ncurses.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <map>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <fstream>
#include <algorithm>
#include <climits>
#include <clocale>

// Minimal JSON value extraction (no library dependency)
// a vocoder's codec by tcd's key, named by the modes that use it (as the web page does)
static std::string codec_name(const std::string &k)
{
	return k == "dstar" ? "D-Star" : k == "dmr" ? "DMR/YSF DN" : k == "p25" ? "P25/YSF VW" : k == "m17" ? "M17" : k == "mixed" ? "D-Star + DMR/YSF DN" : k;
}

static std::string json_str(const std::string &json, const std::string &key)
{
	std::string search = "\"" + key + "\":\"";
	auto pos = json.find(search);
	if (pos == std::string::npos) return "";
	pos += search.size();
	auto end = json.find('"', pos);
	if (end == std::string::npos) return "";
	return json.substr(pos, end - pos);
}

static double json_num(const std::string &json, const std::string &key)
{
	std::string search = "\"" + key + "\":";
	auto pos = json.find(search);
	if (pos == std::string::npos) return 0.0;
	pos += search.size();
	return strtod(json.c_str() + pos, nullptr);
}

static bool json_bool(const std::string &json, const std::string &key)
{
	std::string search = "\"" + key + "\":";
	auto pos = json.find(search);
	if (pos == std::string::npos) return false;
	pos += search.size();
	return json[pos] == 't';
}

static int json_int(const std::string &json, const std::string &key)
{
	return (int)json_num(json, key);
}

// numbers as the terminal's locale writes them (LANG, LC_NUMERIC): 134.853 and
// -12,3 in German, 134,853 and -12.3 in English, ungrouped in the C locale.
// Read once by numeric_locale(); LC_NUMERIC itself stays "C", so the JSON
// numbers still parse with their '.'
static std::string g_thousands_sep;
static std::string g_grouping;
static char g_decimal_point = '.';

static void numeric_locale()
{
	if (setlocale(LC_NUMERIC, ""))
	{
		const struct lconv *lc = localeconv();
		g_thousands_sep = lc->thousands_sep ? lc->thousands_sep : "";
		g_grouping = lc->grouping ? lc->grouping : "";
		if (lc->decimal_point && lc->decimal_point[0] && !lc->decimal_point[1])
			g_decimal_point = lc->decimal_point[0];
	}
	setlocale(LC_NUMERIC, "C");
	// a separator of more than one byte (the no-break spaces of French or
	// Russian) as a plain space: this ncurses terminal shows single bytes
	if (g_thousands_sep.size() > 1)
		g_thousands_sep = " ";
}

// a count with its thousands grouped by the locale
static std::string thousands(long long v)
{
	std::string s = std::to_string(v < 0 ? -v : v);
	if (!g_thousands_sep.empty() && !g_grouping.empty())
	{
		size_t g = 0;
		int size = g_grouping[0];
		for (long i = long(s.size()) - size; size > 0 && size != CHAR_MAX && i > 0; i -= size)
		{
			s.insert(size_t(i), g_thousands_sep);
			if (g + 1 < g_grouping.size())
				size = g_grouping[++g];
		}
	}
	return v < 0 ? "-" + s : s;
}
#define TS(v) thousands(v).c_str()

// a printf of a number with a fraction, its decimal point as the locale has it
static std::string fraction(const char *format, double v)
{
	char buf[32];
	snprintf(buf, sizeof(buf), format, v);
	std::string s = buf;
	if (g_decimal_point != '.')
		std::replace(s.begin(), s.end(), '.', g_decimal_point);
	return s;
}

// Extract a JSON sub-object by key
static std::string json_obj(const std::string &json, const std::string &key)
{
	std::string search = "\"" + key + "\":{";
	auto pos = json.find(search);
	if (pos == std::string::npos) return "";
	pos = json.find('{', pos);
	int depth = 0;
	size_t start = pos;
	for (size_t i = pos; i < json.size(); i++)
	{
		if (json[i] == '{') depth++;
		else if (json[i] == '}') { depth--; if (depth == 0) return json.substr(start, i - start + 1); }
	}
	return "";
}

// Extract JSON array
static std::string json_arr(const std::string &json, const std::string &key)
{
	std::string search = "\"" + key + "\":[";
	auto pos = json.find(search);
	if (pos == std::string::npos) return "[]";
	pos = json.find('[', pos);
	int depth = 0;
	size_t start = pos;
	for (size_t i = pos; i < json.size(); i++)
	{
		if (json[i] == '[') depth++;
		else if (json[i] == ']') { depth--; if (depth == 0) return json.substr(start, i - start + 1); }
	}
	return "[]";
}

// Split array into objects
static std::vector<std::string> json_arr_items(const std::string &arr)
{
	std::vector<std::string> items;
	int depth = 0;
	size_t start = 0;
	for (size_t i = 0; i < arr.size(); i++)
	{
		if (arr[i] == '{') { if (depth == 0) start = i; depth++; }
		else if (arr[i] == '}') { depth--; if (depth == 0) items.push_back(arr.substr(start, i - start + 1)); }
	}
	return items;
}

// The strings of an array of strings (no escapes: module labels)
static std::vector<std::string> json_arr_strings(const std::string &arr)
{
	std::vector<std::string> out;
	for (size_t i = arr.find('"'); i != std::string::npos; i = arr.find('"', i))
	{
		const size_t end = arr.find('"', i + 1);
		if (end == std::string::npos)
			break;
		out.push_back(arr.substr(i + 1, end - i - 1));
		i = end + 1;
	}
	return out;
}

// A module label: the letter ("F") with one reflector, "name/Letter" ("club/F",
// name of 1-8 letters or digits) with several; a private channel is "P1" .. "P26",
// "club/P1"
static bool is_module_label(const std::string &k)
{
	const size_t slash = k.find('/');
	const std::string part = slash == std::string::npos ? k : k.substr(slash + 1);
	for (size_t i = 0; i < slash && slash != std::string::npos; i++)
		if (!isalnum((unsigned char)k[i]))
			return false;
	if (slash != std::string::npos && (slash < 1 || slash > 8))
		return false;
	if (part.size() == 1)
		return part[0] >= 'A' && part[0] <= 'Z';
	if (part.size() < 2 || part.size() > 3 || part[0] != 'P')
		return false;
	for (size_t i = 1; i < part.size(); i++)
		if (!isdigit((unsigned char)part[i]))
			return false;
	return true;
}

// a private channel's number in its label ("club/P12": 12), 0 for a module
static int private_number(const std::string &label)
{
	const std::string part = label.substr(label.find('/') + 1);	// npos + 1 = 0
	return part.size() > 1 && part[0] == 'P' ? atoi(part.c_str() + 1) : 0;
}

// Extract module keys from {"modules":{"F":{...},"S":{...}}} (or "club/F")
static std::map<std::string, std::string> json_modules(const std::string &json)
{
	std::map<std::string, std::string> result;
	std::string mods = json_obj(json, "modules");
	if (mods.empty()) return result;

	// Find each single-letter key
	size_t pos = 0;
	while ((pos = mods.find("\"", pos)) != std::string::npos)
	{
		pos++;
		const size_t endq = mods.find('"', pos);
		if (endq == std::string::npos) break;
		const std::string key = mods.substr(pos, endq - pos);
		if (is_module_label(key) && endq + 1 < mods.size() && mods[endq + 1] == ':')
		{
			const std::string mod = key;
			auto brace = mods.find('{', pos);
			if (brace == std::string::npos) break;
			int depth = 0;
			for (size_t i = brace; i < mods.size(); i++)
			{
				if (mods[i] == '{') depth++;
				else if (mods[i] == '}')
				{
					depth--;
					if (depth == 0)
					{
						result[mod] = mods.substr(brace, i - brace + 1);
						pos = i + 1;
						break;
					}
				}
			}
		}
	}
	return result;
}

// Items put one after the other, wrapped at the screen width: a line is printed
// when the next item does not fit, the next one starts with the indent. At most
// max_lines lines (0: no limit) and none from row cut_row on; what does not fit
// ends in "..." within the width. flush() prints the last line (from row
// flush_row on nothing is printed).
struct Wrap
{
	int &row;
	const int cols, cut_row, flush_row, max_lines;
	const std::string indent;
	std::string line;
	int lines = 0;
	bool cut = false;

	Wrap(int &r, int c, int cut_at, int flush_at, int max, const std::string &ind, const std::string &first = std::string())
		: row(r), cols(c), cut_row(cut_at), flush_row(flush_at), max_lines(max), indent(ind), line(first.empty() ? ind : first) {}
	void put(const std::string &item)
	{
		if (cut)
			return;
		if (line.size() > indent.size() && int(line.size() + item.size()) > cols)
		{
			if ((max_lines && lines == max_lines - 1) || row >= cut_row)
			{
				// within the width, so the mark shows
				if (int(line.size()) > cols - 3)
					line.resize(size_t(std::max(0, cols - 3)));
				line += "...";
				cut = true;
				return;
			}
			mvprintw(row++, 0, "%.*s", cols, line.c_str());
			lines++;
			line = indent;
		}
		line += item;
	}
	void flush()
	{
		if (line.size() > indent.size() && row < flush_row)
			mvprintw(row++, 0, "%.*s", cols, line.c_str());
		line = indent;
	}
};

// Module labels as the items of a Wrap: letters run together with one reflector
// (as always), "name/Letter" labels apart by a space
static void put_labels(Wrap &w, const std::vector<std::string> &labels)
{
	bool several = false;
	for (const auto &l : labels)
		several = several || l.size() > 1;
	if (several)
		for (const auto &l : labels)
			w.put(l + " ");
	else
	{
		std::string all;
		for (const auto &l : labels)
			all += l;
		if (!all.empty())
			w.put(all);
	}
}

// A line of items, each of pieces in their own attributes: an item that would pass
// the width starts the next row at the indent, its leading blanks dropped. Nothing
// is printed from row last on (the line ends in "..."). row ends on the last row printed;
// draw false only counts the rows.
struct Piece
{
	std::string text;
	attr_t attr;
};
using Item = std::vector<Piece>;

static void put_items(int &row, int x, int cols, int indent, int last, const std::vector<Item> &items, bool draw = true)
{
	int col = x;
	for (const auto &it : items)
	{
		std::string all;
		for (const auto &p : it)
			all += p.text;
		const size_t end = all.find_last_not_of(' ');
		const int len = end == std::string::npos ? 0 : int(end) + 1;
		bool lead = false;
		if (col > indent && col > x && col + len > cols)
		{
			if (row + 1 >= last)
			{
				// no row left: "..." within the width, so the cut shows
				if (draw)
					mvprintw(row, std::max(0, std::min(col, cols - 3)), "...");
				return;
			}
			row++;
			col = indent;
			lead = true;
		}
		for (const auto &p : it)
		{
			std::string t = p.text;
			if (lead)
			{
				t.erase(0, t.find_first_not_of(' ') == std::string::npos ? t.size() : t.find_first_not_of(' '));
				lead = t.empty();
			}
			if (draw)
			{
				attron(p.attr);
				mvprintw(row, col, "%.*s", std::max(0, cols - col), t.c_str());
				attroff(p.attr);
			}
			col += int(t.size());
		}
	}
}

struct ModuleData
{
	std::string codec_in;
	std::string direct;     // the targets coded from the stream's frames directly (tcd 0.20.0)
	double rms_in, peak_in, rms_out, peak_out;
	double agc_gain, idle;
	bool agc_gate;
	int pkts_in, pkts_out;
	bool standby, linked;   // StandbyModules: a standby module has a link only while no other tcd has it
};

struct DeviceData
{
	std::string serial, type, role;
	int buf_depth, errors;
	bool online;
	std::vector<std::string> ch_modules;  // active module per channel
};

static volatile sig_atomic_t g_resize = 0;
static void handle_winch(int) { g_resize = 1; }

// Draw a horizontal VU bar
static void draw_vu(int y, int x, int width, const char *label, double rms, double peak)
{
	// Scale: -60 dBFS = empty, 0 dBFS = full
	// sized to the width, a narrow terminal gets a short bar
	const int bar_w = std::max(0, width - 14);  // label(8) + value(6)

	double frac = (rms + 60.0) / 60.0;
	if (frac < 0) frac = 0;
	if (frac > 1) frac = 1;
	int filled = (int)(frac * bar_w);

	double pfrac = (peak + 60.0) / 60.0;
	if (pfrac < 0) pfrac = 0;
	if (pfrac > 1) pfrac = 1;
	int peak_pos = (int)(pfrac * bar_w);

	mvprintw(y, x, "%-7s ", label);

	for (int i = 0; i < bar_w; i++)
	{
		if (i == peak_pos)
		{
			attron(COLOR_PAIR(4) | A_BOLD);
			addch('|');
			attroff(COLOR_PAIR(4) | A_BOLD);
		}
		else if (i < filled)
		{
			// Green < -18, Yellow < -6, Red >= -6
			double db_at = -60.0 + (double)i / bar_w * 60.0;
			if (db_at >= -6) attron(COLOR_PAIR(3));
			else if (db_at >= -18) attron(COLOR_PAIR(2));
			else attron(COLOR_PAIR(1));
			addch('#');
			attroff(COLOR_PAIR(1) | COLOR_PAIR(2) | COLOR_PAIR(3));
		}
		else
		{
			attron(COLOR_PAIR(5));
			addch('-');
			attroff(COLOR_PAIR(5));
		}
	}

	char val[16];
	if (rms > -99) snprintf(val, sizeof(val), "%s", fraction("%5.1f", rms).c_str());
	else snprintf(val, sizeof(val), " -inf");
	mvprintw(y, x + 8 + bar_w, "%s", val);
}

// Draw signal flow line; one that would pass the width goes on at the next row
// (draw false: only row moves, to the flow's last row)
static void draw_flow(int &row, int x, int cols, int last, const ModuleData &m, const std::string &cfg_json, bool draw = true)
{
	if (m.codec_in == "none" || m.idle > 2.0)
	{
		if (!draw)
			return;
		attron(COLOR_PAIR(5));
		mvprintw(row, x, "%s", !m.standby ? "idle" : m.linked ? "idle (standby, taken over)" : "standby: another transcoder has this module");
		attroff(COLOR_PAIR(5));
		return;
	}

	const Piece arrow { " > ", attr_t(COLOR_PAIR(5)) };
	std::vector<Item> items;
	char buf[32];

	// Source codec
	items.push_back({ { m.codec_in, attr_t(COLOR_PAIR(1) | A_BOLD) }, arrow });

	// Pre-AGC level
	snprintf(buf, sizeof(buf), "PCM %.0fdB", m.rms_in);
	items.push_back({ { buf, attr_t(COLOR_PAIR(2)) }, arrow });

	// AGC
	if (json_bool(cfg_json, "agc_enabled"))
	{
		if (m.agc_gate)
			items.push_back({ { "GATE", attr_t(COLOR_PAIR(3) | A_BOLD) }, arrow });
		else
		{
			snprintf(buf, sizeof(buf), "AGC %sdB", fraction("%+.1f", m.agc_gain).c_str());
			items.push_back({ { buf, attr_t(COLOR_PAIR(6) | A_BOLD) }, arrow });
		}
	}
	else
		items.push_back({ { "no AGC", attr_t(COLOR_PAIR(5)) }, arrow });

	// Post-AGC level
	snprintf(buf, sizeof(buf), "PCM %.0fdB", m.rms_out);
	items.push_back({ { buf, attr_t(COLOR_PAIR(2)) }, arrow });

	// Target codecs, each an item
	const attr_t t = COLOR_PAIR(3) | A_BOLD;
	// a target coded from the stream's frames directly gets a '*'
	auto mark = [&](const char *name, const char *shown = nullptr) { return Item { { std::string(shown ? shown : name) + (m.direct.find(name) != std::string::npos ? "* " : " "), t } }; };
	if (m.codec_in.find("Star") == std::string::npos) items.push_back(mark("D-Star"));
	if (m.codec_in.find("DMR") == std::string::npos) items.push_back(mark("DMR/YSF/NXDN"));
	if (m.codec_in.find("Codec2") == std::string::npos) items.push_back({ { "M17 ", t } });
	if (m.codec_in.find("P25") == std::string::npos) items.push_back(mark("P25", "P25/YSF VW"));
	if (m.codec_in != "USRP") items.push_back({ { "USRP ", t } });
	if (m.codec_in != "SVX") items.push_back({ { "SVX", t } });
	put_items(row, x, cols, x + 2, last, items, draw);
}

// MonitorStatsPort of the tcd.ini at path, 0 without one
static int StatsPortOf(const char *path)
{
	std::ifstream ini(path);
	std::string line;
	while (std::getline(ini, line))
	{
		line = line.substr(0, line.find('#'));
		const auto eq = line.find('=');
		if (eq == std::string::npos)
			continue;
		std::string key = line.substr(0, eq);
		key.erase(key.find_last_not_of(" \t") + 1);
		key.erase(0, key.find_first_not_of(" \t"));
		if (key == "MonitorStatsPort")
			return atoi(line.c_str() + eq + 1);
	}
	return 0;
}

int main(int argc, char *argv[])
{
	numeric_locale();
	const char *host = "127.0.0.1";
	int port = 8081;
	// without a port: the one of this machine's tcd.ini ($TCD_INI, the Docker
	// image's, a native install's), else 8081
	for (const char *ini : { (const char *)getenv("TCD_INI"), "/usr/local/etc/tcd/tcd.ini", "/usr/local/etc/tcd.ini" })
	{
		const int p = ini ? StatsPortOf(ini) : 0;
		if (p > 0 && p < 65536)
		{
			port = p;
			break;
		}
	}
	// tcd's MonitorPassword (and MonitorUser when it has one), asked by tcd from other hosts than 127.0.0.1
	std::string password = getenv("TCD_MONITOR_PASSWORD") ? getenv("TCD_MONITOR_PASSWORD") : "";
	std::string user = getenv("TCD_MONITOR_USER") ? getenv("TCD_MONITOR_USER") : "";

	// tcdmon [-u user] [-p password] [host [port]]
	int pos = 0;
	for (int i = 1; i < argc; i++)
	{
		if (0 == strcmp(argv[i], "-p") && i + 1 < argc)
			password = argv[++i];
		else if (0 == strcmp(argv[i], "-u") && i + 1 < argc)
			user = argv[++i];
		else if (0 == strcmp(argv[i], "-h") || 0 == strcmp(argv[i], "--help"))
		{
			printf("usage: %s [-u user] [-p password] [host [port]]   (default 127.0.0.1 and the MonitorStatsPort of $TCD_INI, /usr/local/etc/tcd/tcd.ini or /usr/local/etc/tcd.ini, else 8081; -u: tcd's MonitorUser, else TCD_MONITOR_USER; without -p the password from TCD_MONITOR_PASSWORD or a prompt, -p shows it in the process list)\n", argv[0]);
			return 0;
		}
		else if (pos == 0) { host = argv[i]; pos++; }
		else if (pos == 1) { port = atoi(argv[i]); pos++; }
	}

	// Connect to tcd stats socket
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0) { perror("socket"); return 1; }

	struct sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_port = htons(port);
	if (inet_pton(AF_INET, host, &addr.sin_addr) != 1)
	{
		struct hostent *he = gethostbyname(host);
		if (!he) { fprintf(stderr, "Cannot resolve %s\n", host); return 1; }
		memcpy(&addr.sin_addr, he->h_addr_list[0], he->h_length);
	}

	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0)
	{
		fprintf(stderr, "Cannot connect to %s:%d: %s\n", host, port, strerror(errno));
		return 1;
	}

	// tcd asks for its MonitorPassword with a line "AUTH", else it starts with the stats
	std::string first;
	{
		struct pollfd pfd = { fd, POLLIN, 0 };
		char c;
		while (poll(&pfd, 1, 3000) > 0 && recv(fd, &c, 1, 0) == 1 && c != '\n' && first.size() < 65536)
			first += c;
	}
	if (first == "AUTH")
	{
		if (password.empty())
		{
			const char *p = getpass("tcd monitor password: ");
			password = p ? p : "";
		}
		// with a MonitorUser "AUTH <user>:<password>"
		const std::string line = "AUTH " + (user.empty() ? password : user + ":" + password) + "\n";
		send(fd, line.c_str(), line.size(), 0);
		std::string answer;
		struct pollfd pfd = { fd, POLLIN, 0 };
		char c;
		while (poll(&pfd, 1, 5000) > 0 && recv(fd, &c, 1, 0) == 1 && c != '\n' && answer.size() < 64)
			answer += c;
		if (answer != "OK")
		{
			fputs(user.empty() ? "tcd refused the password (with a MonitorUser in tcd.ini give it with -u or TCD_MONITOR_USER)\n" : "tcd refused the user or password\n", stderr);
			return 1;
		}
		first.clear();
	}

	// Non-blocking reads
	int flags = fcntl(fd, F_GETFL, 0);
	fcntl(fd, F_SETFL, flags | O_NONBLOCK);

	// Setup ncurses
	signal(SIGWINCH, handle_winch);
	initscr();
	cbreak();
	noecho();
	nodelay(stdscr, TRUE);
	curs_set(0);
	keypad(stdscr, TRUE);

	if (has_colors())
	{
		start_color();
		use_default_colors();
		init_pair(1, COLOR_GREEN, -1);
		init_pair(2, COLOR_YELLOW, -1);
		init_pair(3, COLOR_RED, -1);
		init_pair(4, COLOR_WHITE, -1);
		// dark gray where the terminal has 16 colours; with 8 (docker exec, TERM=xterm)
		// colour 8 does not exist and the pair would draw black on black
		init_pair(5, COLORS > 8 ? 8 : COLOR_WHITE, -1);
		init_pair(6, COLOR_MAGENTA, -1);
		init_pair(7, COLOR_CYAN, -1);
	}

	std::string linebuf;
	std::string last_json = first;	// the first stats line, read during the login check

	while (true)
	{
		// Check for keypress
		int ch = getch();
		if (ch == 'q' || ch == 'Q') break;

		if (g_resize)
		{
			g_resize = 0;
			endwin();
			refresh();
		}

		// Read data from stats socket
		char buf[8192];
		ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
		if (n > 0)
		{
			buf[n] = '\0';
			linebuf += buf;

			// Process complete lines
			size_t nlpos;
			while ((nlpos = linebuf.find('\n')) != std::string::npos)
			{
				last_json = linebuf.substr(0, nlpos);
				linebuf.erase(0, nlpos + 1);
			}
		}
		else if (n == 0)
		{
			// Connection closed
			break;
		}

		if (last_json.empty())
		{
			usleep(50000);
			continue;
		}

		// Parse and render
		auto modules = json_modules(last_json);
		bool several = false;	// several reflectors: the labels are "name/Letter"
		bool spaced = false;	// labels longer than a letter: apart by a space
		for (const auto &kv : modules)
		{
			several = several || kv.first.find('/') != std::string::npos;
			spaced = spaced || kv.first.size() > 1;
		}
		auto dev_arr = json_arr(last_json, "devices");
		auto dev_items = json_arr_items(dev_arr);
		auto ref_json = json_obj(last_json, "reflector");
		auto cfg_json = json_obj(last_json, "config");

		int rows, cols;
		getmaxyx(stdscr, rows, cols);

		erase();

		// Header
		attron(COLOR_PAIR(7) | A_BOLD);
		{
			std::string ver = json_str(last_json, "version");
			mvprintw(0, 0, "TCD Transcoder Monitor%s%s", ver.empty() ? "" : " ", ver.c_str());
		}
		attroff(COLOR_PAIR(7) | A_BOLD);

		// Reflector status
		bool ref_conn = json_bool(ref_json, "connected");
		int ref_rx = json_int(ref_json, "pkts_rx");
		int ref_tx = json_int(ref_json, "pkts_tx");
		{
			char counts[48];
			const int n = snprintf(counts, sizeof(counts), "RX:%s TX:%s", TS(ref_rx), TS(ref_tx));
			const char *state = ref_conn ? "Reflector: CONNECTED" : "Reflector: DISCONNECTED";
			const int x = cols - n - 1;
			attron(ref_conn ? COLOR_PAIR(1) : (COLOR_PAIR(3) | A_BOLD));
			mvprintw(0, std::max(0, x - int(strlen(state)) - 2), "%s", state);
			attroff(COLOR_PAIR(1) | COLOR_PAIR(3) | A_BOLD);
			mvprintw(0, std::max(0, x), "%s", counts);
		}

		int row = 2;
		if (several)
		{
			// "ra 1/1, rb 1/1": the regular modules linked of those of each reflector (no standby ones)
			Wrap w(row, cols, 2, 2, 1, "", "");
			row = 1;
			bool first = true;
			for (const auto &rj : json_arr_items(json_arr(last_json, "reflectors")))
			{
				char c[64];
				snprintf(c, sizeof(c), "%s%s %d/%d", first ? "" : ", ", json_str(rj, "name").c_str(), json_int(rj, "linked"), json_int(rj, "modules"));
				first = false;
				w.put(c);
			}
			attron(COLOR_PAIR(7));
			w.flush();
			attroff(COLOR_PAIR(7));
			row = 2;
		}

		// Modules: a card for each module on the air, as the web dashboard's
		// compact view; the others in one line with their state
		std::vector<std::string> idle_mods, standby_mods, more_mods;
		std::vector<std::pair<std::string, std::string>> privs;	// the private channels, below the modules
		for (auto &[mod, mj] : modules)
		{
			if (private_number(mod))
			{
				privs.push_back({ mod, mj });
				continue;
			}
			ModuleData m;
			m.codec_in = json_str(mj, "codec_in");
			// by the names of the vocoder table (the targets look for "DMR" and "P25" in it)
			if (m.codec_in == "DMR/YSF") m.codec_in = "DMR/YSF DN";
			else if (m.codec_in.find("P25") != std::string::npos) m.codec_in = "P25/YSF VW";
			m.direct = json_str(mj, "direct");
			m.rms_in = json_num(mj, "rms_in");
			m.peak_in = json_num(mj, "peak_in");
			m.rms_out = json_num(mj, "rms_out");
			m.peak_out = json_num(mj, "peak_out");
			m.agc_gain = json_num(mj, "agc_gain");
			m.agc_gate = json_bool(mj, "agc_gate");
			m.idle = json_num(mj, "idle");
			m.pkts_in = json_int(mj, "pkts_in");
			m.pkts_out = json_int(mj, "pkts_out");
			m.standby = json_bool(mj, "standby");
			m.linked = json_bool(mj, "linked");

			bool active = (m.codec_in != "none" && m.idle < 2.0);
			if (!active)
			{
				// standby: another transcoder has the module (taken over ones are ours, idle)
				(m.standby && !m.linked ? standby_mods : idle_mods).push_back(mod);
				continue;
			}
			// a card: header, flow (its wrapped rows too), two meters, a gap; below it
			// room for the lists, the Hardware row and the key line. A terminal too
			// narrow for the flow line wraps the rows below as well: then room for
			// the Hardware row's second row, a device row and Software too
			int flow_end = row;
			draw_flow(flow_end, 2, cols, rows, m, cfg_json, false);
			const int wrapped = flow_end - row;
			if (row >= rows - 8 - wrapped - (wrapped ? 3 : 0))
			{
				more_mods.push_back(mod);	// no room for its card: named below
				continue;
			}

			// Module header
			attron(COLOR_PAIR(7) | A_BOLD);
			mvprintw(row, 0, "Module %s", mod.c_str());
			attroff(COLOR_PAIR(7) | A_BOLD);
			attron(COLOR_PAIR(2));
			printw("  [%s]", m.codec_in.c_str());
			attroff(COLOR_PAIR(2));
			printw("  pkts: %s/%s", TS(m.pkts_in), TS(m.pkts_out));
			row++;

			// Signal flow
			draw_flow(row, 2, cols, rows - 1, m, cfg_json);
			row++;

			// VU meters
			draw_vu(row, 2, cols - 4, "Pre", m.rms_in, m.peak_in);
			row++;
			draw_vu(row, 2, cols - 4, "Post", m.rms_out, m.peak_out);
			row++;

			row++;  // spacing
		}
		if (!more_mods.empty())
		{
			attron(COLOR_PAIR(7));
			Wrap w(row, cols, rows - 1, rows, 0, "  ", "Also on the air (no room for their cards): ");
			put_labels(w, more_mods);
			w.flush();
			attroff(COLOR_PAIR(7));
		}
		if (!idle_mods.empty() || !standby_mods.empty())
		{
			attron(COLOR_PAIR(5));
			Wrap w(row, cols, rows - 1, rows, 0, "  ", modules.size() == privs.size() + idle_mods.size() + standby_mods.size() ? "No module on the air" : "Not on the air");
			if (!idle_mods.empty())
			{
				w.put("  idle: ");
				put_labels(w, idle_mods);
			}
			if (!standby_mods.empty())
			{
				w.put("  standby (another transcoder has them): ");
				put_labels(w, standby_mods);
			}
			w.flush();
			attroff(COLOR_PAIR(5));
			row++;
		}

		// Private calls: the channels in use with their vocoder and level, never a station
		if (!privs.empty() && row < rows - 3)
		{
			std::sort(privs.begin(), privs.end(), [](const auto &a, const auto &b) {
				const std::string ra = a.first.substr(0, a.first.find('/') + 1), rb = b.first.substr(0, b.first.find('/') + 1);
				return ra != rb ? ra < rb : private_number(a.first) < private_number(b.first);
			});
			int used = 0;
			for (const auto &[mod, mj] : privs)
				used += json_str(mj, "codec_in") != "none" && json_num(mj, "idle") < 2.0;
			attron(COLOR_PAIR(7) | A_BOLD);
			mvprintw(row++, 0, "Private calls: %d of %d channels in use", used, int(privs.size()));
			attroff(COLOR_PAIR(7) | A_BOLD);
			for (const auto &[mod, mj] : privs)
			{
				if (json_str(mj, "codec_in") == "none" || json_num(mj, "idle") >= 2.0 || row >= rows - 3)
					continue;
				std::string codec = json_str(mj, "codec_in");
				if (codec == "DMR/YSF") codec = "DMR/YSF DN";
				else if (codec.find("P25") != std::string::npos) codec = "P25/YSF VW";
				mvprintw(row++, 0, "  %-10s [%s]  post: %.1f dB  pkts: %s/%s", mod.c_str(), codec.c_str(), json_num(mj, "rms_out"),
					TS(json_int(mj, "pkts_in")), TS(json_int(mj, "pkts_out")));
			}
			row++;
		}

		// Hardware: the free AMBE channels of each codec, fixed, pool or balance (then its lanes), then the devices
		// (not on the last row, the key line's)
		if (row < rows - 1)
		{
			auto hw = json_obj(last_json, "hw_channels");
			auto ds = json_obj(hw, "dstar"), dm = json_obj(hw, "dmr");
			// wrapped after a comma where it would pass the width
			const Piece head { "Hardware", attr_t(COLOR_PAIR(7) | A_BOLD) };
			std::vector<Item> items;
			if (!dev_items.empty())
			{
				char buf[96];
				snprintf(buf, sizeof(buf), "  AMBE channels: D-Star %d of %d in use, ", json_int(ds, "busy"), json_int(ds, "total"));
				items.push_back({ head, { buf, A_NORMAL } });
				snprintf(buf, sizeof(buf), "DMR/YSF DN %d of %d in use, ", json_int(dm, "busy"), json_int(dm, "total"));
				items.push_back({ { buf, A_NORMAL } });
				items.push_back({ { json_int(cfg_json, "device_pool") == 2 ? "balance (round the lanes)" : json_int(cfg_json, "device_pool") ? "pool (any module)" : "fixed (one per module)", A_NORMAL } });
			}
			else
				items.push_back({ head, { "  no AMBE device", A_NORMAL } });
			put_items(row, 0, cols, 2, rows - 1, items);
		}
		row++;
		// balance: the module on each lane now and the streams it took in the last hour
		if (json_int(cfg_json, "device_pool") == 2 && row < rows - 2)
		{
			mvprintw(row++, 0, "%.*s", cols, ("  Lanes (a QSO keeps its lane " + std::to_string(json_int(cfg_json, "device_sticky")) + " s; module now, streams in the last hour):").c_str());
			// the lanes over two rows at most (a map grows with the devices), then "..."
			// so the devices keep their rows
			Wrap w(row, cols, rows - 2, rows - 1, 2, "   ");
			for (const auto &lj : json_arr_items(json_arr(last_json, "lanes")))
			{
				const std::string mod = json_str(lj, "module");
				std::string label = json_str(lj, "label");
				if (label.empty())
					label = json_str(lj, "name");
				// a pair's map (tcd 0.23.23): each device's channels, the lane's D-Star
				// 'D' and DMR 'M', the others '.', devices apart by '|': [DM.|...|.]
				// ("cells": [[device, channel, 0 D-Star | 1 DMR], ...])
				const std::string cells = json_arr(lj, "cells");
				std::vector<std::pair<int, int>> lit;
				std::vector<int> mode;
				for (size_t p = 1; p < cells.size(); p++)
				{
					int dv = -1, ch = -1, md = 0, used = 0;
					if (cells[p] == '[' && sscanf(cells.c_str() + p, "[%d,%d,%d]%n", &dv, &ch, &md, &used) == 3 && used > 0)
					{
						lit.push_back({ dv, ch });
						mode.push_back(md);
						p += size_t(used) - 1;
					}
				}
				if (!lit.empty())
				{
					std::string map = "[";
					for (size_t d = 0; d < dev_items.size(); d++)
					{
						const int n = json_str(dev_items[d], "type") == "DV3003" ? 3 : 1;
						if (d)
							map += "|";
						for (int c = 0; c < n; c++)
						{
							// a mode the pair codes in a plugin now (soft) leaves its channel unused
							const auto it = std::find(lit.begin(), lit.end(), std::make_pair(int(d), c));
							const int md = it == lit.end() ? -1 : mode[size_t(it - lit.begin())];
							map += md < 0 || (json_int(lj, "soft") & (md == 1 ? 2 : 1)) ? '.' : (md == 1 ? 'M' : 'D');
						}
					}
					label = map + "]";
				}
				// what a pair codes in a plugin (tcd 0.23.24): " +D", " +M"
				if (const int soft = json_int(lj, "soft"))
					label += std::string(" +") + (soft & 1 ? "D" : "") + (soft & 2 ? "M" : "");
				// a tcd before 0.23.20 has no hour: its streams so far
				const bool hour = lj.find("\"hour\":") != std::string::npos;
				// a pair out of the round: tcd 0.23.21 says so per lane; 0.23.20 left the
				// pairs out with D-Star and DMR both on a plugin
				bool out = json_bool(lj, "out");
				if (lj.find("\"out\":") == std::string::npos)
				{
					const auto lcodecs = json_obj(last_json, "codecs");
					out = hour && json_bool(lj, "pair") && json_str(json_obj(lcodecs, "dstar"), "use") != "dvsi" && json_str(json_obj(lcodecs, "dmr"), "use") != "dvsi";
				}
				// out of the round: only a module still talking on it, not one keeping it;
				// a plugin lane (any tcd that marks its pairs): every module on it now, coded directly as
				// [A], over PCM as (C)
				std::string on = mod;
				if (!json_bool(lj, "pair") && lj.find("\"pair\":") != std::string::npos)
				{
					std::vector<std::string> now, taken;
					for (const auto &[c, mj] : modules)
						if (json_str(mj, "lane") == json_str(lj, "name") && json_str(mj, "codec_in") != "none" && json_int(mj, "idle") < 2)
						{
							now.push_back(json_str(mj, "direct").empty() ? "(" + c + ")" : "[" + c + "]");
							taken.push_back(c);
						}
					// modules keeping the lane for their next transmission (quiet less than
					// DeviceSticky): ~B
					const int sticky = json_int(cfg_json, "device_sticky");
					for (const auto &[c, mj] : modules)
						if (json_str(mj, "lane") == json_str(lj, "name") && std::find(taken.begin(), taken.end(), c) == taken.end() && json_int(mj, "idle") < sticky)
						{
							now.push_back("~" + c);
							taken.push_back(c);
						}
					if (!mod.empty() && std::find(taken.begin(), taken.end(), mod) == taken.end())
						now.push_back("~" + mod);
					// with several reflectors the labels apart by a space
					on.clear();
					for (const auto &n : now)
						on += (spaced && !on.empty() ? " " : "") + n;
				}
				else if (out)
				{
					on.clear();
					for (const auto &[c, mj] : modules)
						if (json_str(mj, "lane") == json_str(lj, "name") && json_str(mj, "codec_in") != "none" && json_int(mj, "idle") < 2)
						{
							on = c;
							break;
						}
				}
				w.put(" " + label + " " + (on.empty() ? "-" : on) + " " + std::to_string(json_int(lj, hour ? "hour" : "streams")) + (hour ? "/h" : "") + (out ? " out" : "") + "  ");
			}
			w.flush();
		}

		for (auto &dj : dev_items)
		{
			if (row >= rows - 1)
				break;
			std::string serial = json_str(dj, "serial");
			std::string type = json_str(dj, "type");
			std::string role = codec_name(json_str(dj, "role"));
			bool online = json_bool(dj, "online");
			int bufd = json_int(dj, "buf_depth");
			int errs = json_int(dj, "errors");

			// Parse active channels
			auto ch_arr = json_arr(dj, "channels");
			auto ch_items = json_arr_items(ch_arr);
			std::string active_mods;
			std::vector<std::string> active_list;
			int active_count = 0;
			for (auto &cj : ch_items)
			{
				std::string m = json_str(cj, "module");
				if (!m.empty()) { active_count++; if (!active_mods.empty()) active_mods += ","; active_mods += m; active_list.push_back(m); }
			}
			int total_ch = (type == "DV3003") ? 3 : 1;
			// numbered as in the monitor's device table: every DV3003, a DV3000 when there are several
			{
				int nth = 0, of = 0;
				for (auto &oj : dev_items)
					if (json_str(oj, "type") == type)
					{
						of++;
						if (&oj <= &dj)
							nth = of;
					}
				// a DV3003 alone is numbered from tcd 0.23.22 on, as its lanes are
				int ma = 0, mi = 0, pa = 0;
				const bool numbered = sscanf(json_str(last_json, "version").c_str(), "%d.%d.%d", &ma, &mi, &pa) == 3
					&& (ma > 0 || mi > 23 || (mi == 23 && pa >= 22));
				if (of > 1 || (type == "DV3003" && numbered))
					type += "/" + std::to_string(nth);
			}

			// phased out from the monitor: going (no new streams) or out (closed)
			const int phase = json_int(dj, "phase");
			const attr_t mark_attr = phase == 2 ? attr_t(COLOR_PAIR(5)) : online && active_count > 0 ? attr_t(COLOR_PAIR(7) | A_BOLD) : online ? attr_t(COLOR_PAIR(1)) : attr_t(COLOR_PAIR(3));
			char head[160];
			snprintf(head, sizeof(head), "  %s (%s) [%s]  slots:%d/%d  buf:%d",
				serial.c_str(), type.c_str(), role.c_str(), active_count, total_ch, bufd);
			std::vector<Item> items { { { phase == 2 ? "--" : phase == 1 ? "<-" : online ? (active_count > 0 ? ">>" : "OK") : "!!", mark_attr }, { head, A_NORMAL } } };
			// the modules on its channels; when they would pass the width, on the
			// following lines instead
			bool mods_below = false;
			if (!active_mods.empty())
			{
				if (2 + 2 + int(strlen(head)) + 2 + int(active_mods.size()) > cols)
					mods_below = true;
				else
					items.push_back({ { "  " + active_mods, attr_t(COLOR_PAIR(7)) } });
			}
			// answers lost on the serial line, a silent frame instead
			if (errs > 0)
				items.push_back({ { std::string("  lost:") + TS(errs), attr_t(COLOR_PAIR(3)) } });
			// its frames by their FEC, like the software rows: decoded with corrected
			// errors / uncorrectable (repeated), encoded that fail their FEC
			{
				const int dec = json_int(dj, "decodes"), enc = json_int(dj, "encodes");
				const int fec = json_int(dj, "error_frames"), unc = json_int(dj, "uncorrectable"), bad = json_int(dj, "bad_out");
				items.push_back({ { std::string("  dec:") + TS(dec) + " enc:" + TS(enc), attr_t(COLOR_PAIR(5)) } });
				if (fec || unc || bad)
					items.push_back({ { std::string("  fec:") + TS(fec) + " unc:" + TS(unc) + " bad:" + TS(bad), attr_t(COLOR_PAIR(3)) } });
			}
			if (phase)
				items.push_back({ { std::string("  ") + (phase == 2 ? "phased out" : "phasing out"), A_NORMAL } });
			// the fields that would pass the width on the following rows
			put_items(row, 2, cols, 6, rows - 1, items);
			row++;
			if (mods_below)
			{
				attron(COLOR_PAIR(7));
				Wrap w(row, cols, rows - 1, rows - 1, 0, "      ");
				for (size_t i = 0; i < active_list.size(); i++)
					w.put(active_list[i] + (i + 1 < active_list.size() ? "," : ""));
				w.flush();
				attroff(COLOR_PAIR(7));
			}
		}

		// Software: the codecs of codec plugins and tcd's own vocoders, as many streams as the CPU takes
		// (not on the last row, the key line's)
		if (row < rows - 1)
		{
			attron(COLOR_PAIR(7) | A_BOLD);
			mvprintw(row, 0, "Software");
			attroff(COLOR_PAIR(7) | A_BOLD);
			row++;
		}
		for (const auto &sw_json : json_arr_items(json_arr(last_json, "swvocoders")))
		{
			if (row >= rows - 1)
				break;
			std::string name = json_str(sw_json, "name");
			std::string codec = codec_name(json_str(sw_json, "codec"));
			// the modules on it in the last 2 s (an older tcd: the last one only)
			std::vector<std::string> mods = json_arr_strings(json_arr(sw_json, "active_modules"));
			if (mods.empty() && sw_json.find("\"active_modules\"") == std::string::npos && !json_str(sw_json, "active_module").empty())
				mods.push_back(json_str(sw_json, "active_module"));
			bool active = !mods.empty();
			bool builtin = json_bool(sw_json, "builtin");
			int cached = json_int(sw_json, "cached_streams");
			int enc = json_int(sw_json, "encodes");
			int dec = json_int(sw_json, "decodes");
			int direct = json_int(sw_json, "transcodes");

			char head[160];
			if (builtin)
				snprintf(head, sizeof(head), "  %s (built in) [%s]", name.c_str(), codec.c_str());
			else
				snprintf(head, sizeof(head), "  %s (codec plugin) [%s]  active:%d", name.c_str(), codec.c_str(), cached);
			std::vector<Item> items { { { active ? ">>" : "OK", active ? attr_t(COLOR_PAIR(7) | A_BOLD) : attr_t(COLOR_PAIR(1)) }, { head, A_NORMAL } } };
			// at most 6, then +k; each its own item, so a long list goes on the following row
			for (size_t i = 0; i < mods.size() && i < 6; i++)
				items.push_back({ { (i ? " " : "  ") + mods[i], attr_t(COLOR_PAIR(7)) } });
			if (mods.size() > 6)
				items.push_back({ { " +" + std::to_string(mods.size() - 6), A_NORMAL } });
			items.push_back({ { std::string("  dec:") + TS(dec) + " enc:" + TS(enc) + (direct ? std::string(" direct:") + TS(direct) : std::string()), attr_t(COLOR_PAIR(5)) } });
			// how the decoded frames came out (plugins of codec API 3 report it)
			{
				const int fec = json_int(sw_json, "error_frames"), rep = json_int(sw_json, "repeats"), mute = json_int(sw_json, "mutes");
				if (fec || rep || mute)
					items.push_back({ { std::string("  fec:") + TS(fec) + " rep:" + TS(rep) + " mute:" + TS(mute), attr_t(COLOR_PAIR(3)) } });
			}
			// the fields that would pass the width on the following rows
			put_items(row, 2, cols, 6, rows - 1, items);
			row++;
		}

		// the module workers: their modules, how busy each was and the longest wait
		// of a frame in its queue in the last second (red from 70 % or 20 ms); waiting
		// for a codec plugin without parallel calls counts as work
		{
			const auto items = json_arr_items(json_arr(last_json, "workers"));
			if (!items.empty() && row < rows - 1)
			{
				attron(COLOR_PAIR(7) | A_BOLD);
				mvprintw(row, 0, "Workers");
				attroff(COLOR_PAIR(7) | A_BOLD);
				int x = 7;	// after "Workers"
				for (const auto &wj : items)
				{
					const double busy = json_num(wj, "busy"), wait = json_num(wj, "wait_ms");
					const bool hot = busy >= 70.0 || wait >= 20.0;
					const std::string mods = json_str(wj, "modules");
					char load[32];
					const int n = snprintf(load, sizeof(load), "%.0f%% %.1fms", busy, wait);
					const int width = 2 + int(mods.size()) + 1 + n;
					if (x + width >= cols && x > 7)
					{
						// on to the next line, indented as the first
						if (++row >= rows - 1)
							break;
						x = 7;
					}
					int used = width;
					std::string text = "  " + mods + " ";
					if (x + width >= cols)
					{
						// its labels alone are wider than the line: on the next lines, word by word
						std::string cur = "  ";
						bool full = false;
						size_t p = 0;
						while (p < mods.size())
						{
							size_t e = mods.find(' ', p);
							if (e == std::string::npos) e = mods.size();
							const std::string word = mods.substr(p, e - p) + " ";
							p = e + 1;
							if (x + int(cur.size() + word.size()) + n >= cols && cur.size() > 2)
							{
								mvprintw(row, x, "%s", cur.c_str());
								if (++row >= rows - 1) { full = true; break; }
								x = 7;
								cur = "  ";
							}
							cur += word;
						}
						if (full)
							break;
						text = cur;
						used = int(cur.size()) + n;
					}
					mvprintw(row, x, "%s", text.c_str());
					attron(hot ? (COLOR_PAIR(3) | A_BOLD) : COLOR_PAIR(5));
					printw("%s", load);
					attroff(COLOR_PAIR(3) | COLOR_PAIR(5) | A_BOLD);
					x += used;
				}
				row++;
			}
		}

		// who codes AMBE (and P25, M17) for new streams, when it is not the default
		{
			auto codecs = json_obj(last_json, "codecs");
			std::string ds = json_str(json_obj(codecs, "dstar"), "use"), dm = json_str(json_obj(codecs, "dmr"), "use");
			std::string p2 = json_str(json_obj(codecs, "p25"), "use"), m7 = json_str(json_obj(codecs, "m17"), "use");
			const bool p25 = !p2.empty() && p2 != "op25";
			const bool m17 = !m7.empty() && m7 != "codec2";
			if (row < rows - 1 && !codecs.empty() && (ds != "dvsi" || dm != "dvsi" || p25 || m17))
			{
				attron(COLOR_PAIR(5));
				mvprintw(row++, 2, "Vocoder for new streams: D-Star %s, DMR/YSF DN %s%s%s%s%s", ds.empty() ? "none" : ds.c_str(), dm.empty() ? "none" : dm.c_str(),
				         p25 ? ", P25/YSF VW " : "", p25 ? p2.c_str() : "", m17 ? ", M17 " : "", m17 ? m7.c_str() : "");
				attroff(COLOR_PAIR(5));
			}
		}

		// AGC config summary, where there is room
		row++;
		if (row + 3 < rows) {
		bool agc_on = json_bool(cfg_json, "agc_enabled");
		attron(COLOR_PAIR(5));
		mvprintw(row, 0, "AGC: %s", agc_on ? "ON" : "OFF");
		if (agc_on)
		{
			printw("  Target:%.0f  Attack:%.0f  Release:%.0f  Down:-%.0f",
				json_num(cfg_json, "agc_target"), json_num(cfg_json, "agc_attack"),
				json_num(cfg_json, "agc_release"), json_num(cfg_json, "agc_maxgain_down"));
			row++;
			mvprintw(row, 0, "     digital: Gate:%.0f Up:+%.0f Floor:%.0f   analog: Gate:%.0f Up:+%.0f Floor:%.0f NS:%s %.0f",
				json_num(cfg_json, "agc_digital_noisegate"), json_num(cfg_json, "agc_digital_maxgain_up"),
				json_num(cfg_json, "agc_digital_gatefloor"),
				json_num(cfg_json, "agc_analog_noisegate"), json_num(cfg_json, "agc_analog_maxgain_up"),
				json_num(cfg_json, "agc_analog_gatefloor"), json_str(cfg_json, "agc_analog_noisefilter").c_str(),
				json_num(cfg_json, "agc_analog_noisesuppress"));
		}
		attroff(COLOR_PAIR(5));
		row++;
		attron(COLOR_PAIR(5));
		mvprintw(row, 0, "Out: DSt:%+.0f M17:%+.0f DMR:%+.0f YSF:%+.0f P25:%+.0f USRP:%+.0f",
			json_num(cfg_json, "outgain_dstar"), json_num(cfg_json, "outgain_m17"),
			json_num(cfg_json, "outgain_dmr"), json_num(cfg_json, "outgain_ysf"),
			json_num(cfg_json, "outgain_imbe"), json_num(cfg_json, "outgain_usrp"));
		// X -> X: the AGC in the frames (+) or passed on unchanged (-)
		printw("  X>X DMR%c DSt%c P25%c M17%c USRP%c",
			json_bool(cfg_json, "same_dmr") ? '+' : '-', json_bool(cfg_json, "same_dstar") ? '+' : '-',
			json_bool(cfg_json, "same_p25") ? '+' : '-', json_bool(cfg_json, "same_m17") ? '+' : '-',
			json_bool(cfg_json, "same_usrp") ? '+' : '-');
		attroff(COLOR_PAIR(5));
		}

		row++;
		attron(COLOR_PAIR(5));
		mvprintw(rows - 1, 0, "q=quit  |  %s:%d", host, port);
		attroff(COLOR_PAIR(5));

		refresh();
		usleep(100000);  // 100ms refresh
	}

	endwin();
	close(fd);
	return 0;
}
