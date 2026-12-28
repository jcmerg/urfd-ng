// t_login_pause -- the pause after a wrong password (LoginPause.h)

#include "LoginPause.h"
#include "check.h"

int main()
{
	using std::chrono::seconds;
	const auto t = std::chrono::steady_clock::now();
	CLoginPause p;
	CHECK(!p.IsPaused("a", t));
	p.Failed("a", t);
	CHECK(p.IsPaused("a", t + seconds(1)));
	CHECK(!p.IsPaused("b", t + seconds(1)));
	CHECK(!p.IsPaused("a", t + seconds(2)));
	p.Failed("a", t + seconds(2));		// doubled
	CHECK(p.IsPaused("a", t + seconds(5)));
	CHECK(!p.IsPaused("a", t + seconds(6)));
	for (int i = 0; i < 40; i++)
		p.Failed("a", t);
	CHECK(p.IsPaused("a", t + seconds(299)));
	CHECK(!p.IsPaused("a", t + seconds(300)));
	p.Passed("a");
	CHECK(!p.IsPaused("a", t));
	p.Failed("a", t);
	p.Failed("b", t + seconds(3601));	// the first one is forgotten
	p.Failed("a", t + seconds(3601));
	CHECK(!p.IsPaused("a", t + seconds(3603)));
	p.Clear();
	CHECK(!p.IsPaused("b", t + seconds(3601)));

	CHECK(SameSecret("0123456789abcdef", "0123456789abcdef"));
	CHECK(!SameSecret("0123456789abcdeF", "0123456789abcdef"));
	CHECK(!SameSecret("0123456789abcde", "0123456789abcdef"));
	CHECK(!SameSecret("0123456789abcdefg", "0123456789abcdef"));
	CHECK(!SameSecret("", "0123456789abcdef"));
	return g_Failures;
}
