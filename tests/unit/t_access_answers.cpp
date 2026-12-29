// t_access_answers -- what a program decided and what it is asked (AccessAnswers.h)

#include <vector>

#include "AccessAnswers.h"
#include "check.h"

using A = CAccessAnswers;
using R = A::EResult;
using D = A::EDecision;
using namespace std::chrono_literals;

static const A::Time t0 = A::Time() + 1000h;

static SAccessKey Key(const std::string &who, char module = 'S', bool talk = false, const std::string &auth = "none")
{
	return { who, "M17", module, talk, auth };
}

struct Asker
{
	A a;
	uint64_t ref = 0;	// of the last question

	explicit Asker(A::EFallback fallback = A::EFallback::last, bool connected = true)
	{
		a.SetPolicy(1000ms, fallback);
		a.Connected(connected);
	}
	R Get(const SAccessKey &key, A::Time now) { return a.Get(key, { 0, key.who }, now, ref); }
};

static void Answers()
{
	Asker q;
	CHECK(R::ask == q.Get(Key("N0CALL"), t0) && q.ref);
	const auto first = q.ref;
	CHECK(R::open == q.Get(Key("N0CALL"), t0 + 500ms) && q.ref == first);	// asked once
	CHECK(R::ask == q.Get(Key("N0CALL", 'T'), t0) && q.ref != first);
	CHECK(R::ask == q.Get(Key("N0CALL", 'S', true), t0));
	CHECK(q.a.Answer(first, D::allow, 60s, t0));
	CHECK(!q.a.Answer(first, D::deny, 60s, t0));	// answered already
	CHECK(!q.a.Answer(999, D::deny, 60s, t0));
	CHECK(R::yes == q.Get(Key("N0CALL"), t0 + 59s));
	CHECK(R::ask == q.Get(Key("N0CALL"), t0 + 60s));
	CHECK(R::open == q.Get(Key("N0CALL"), t0 + 60s));	// not the last answer while it is open
	CHECK(q.a.Answer(q.ref, D::deny, 60s, t0 + 60s));
	CHECK(R::no == q.Get(Key("N0CALL"), t0 + 61s));
}

static void Ttl()
{
	Asker q;
	q.Get(Key("A"), t0);
	q.a.Answer(q.ref, D::allow, 0s, t0);
	CHECK(R::yes == q.Get(Key("A"), t0 + 9s) && R::ask == q.Get(Key("A"), t0 + 10s));
	q.a.Answer(q.ref, D::allow, 1000h, t0 + 10s);
	CHECK(R::yes == q.Get(Key("A"), t0 + 24h) && R::ask == q.Get(Key("A"), t0 + 24h + 10s));
	q.a.Answer(q.ref, D::allow, -5s, t0 + 25h);
	CHECK(R::yes == q.Get(Key("A"), t0 + 25h));
}

static void Timeout()
{
	// nobody has answered in time; a late answer counts all the same
	for (const auto f : { A::EFallback::last, A::EFallback::deny, A::EFallback::allow })
	{
		Asker q(f);
		q.Get(Key("A"), t0);
		const auto ref = q.ref;
		const R r = A::EFallback::allow == f ? R::yes : R::no;
		CHECK(R::open == q.Get(Key("A"), t0 + 999ms) && !q.a.Tick(t0 + 999ms));
		CHECK(r == q.Get(Key("A"), t0 + 1s));
		CHECK(q.a.Tick(t0 + 1s) && !q.a.Tick(t0 + 2s));
		CHECK(r == q.Get(Key("A"), t0 + 59s) && q.ref == ref);
		CHECK(q.a.Answer(ref, D::allow, 60s, t0 + 59s) && R::yes == q.Get(Key("A"), t0 + 59s));
	}
	// after kOpen it is asked again, and the old question is over
	Asker q;
	q.Get(Key("A"), t0);
	const auto ref = q.ref;
	CHECK(R::ask == q.Get(Key("A"), t0 + A::kOpen) && !q.a.Answer(ref, D::allow, 60s, t0 + A::kOpen));
	CHECK(q.a.Tick(t0 + 3 * A::kOpen) && 0 == q.a.Size());
}

static void Last()
{
	// the last answer: also after its time, when the program is late or gone
	Asker q;
	q.Get(Key("A"), t0);
	q.a.Answer(q.ref, D::allow, 60s, t0);
	CHECK(q.a.Tick(t0 + 60s) && !q.a.Tick(t0 + 61s) && 1 == q.a.Size());
	CHECK(R::ask == q.Get(Key("A"), t0 + 61s) && R::yes == q.Get(Key("A"), t0 + 62s));
	q.a.Connected(false);
	CHECK(R::yes == q.Get(Key("A"), t0 + 48h) && R::no == q.Get(Key("B"), t0));
	// the others do not keep it
	Asker d(A::EFallback::deny);
	d.Get(Key("A"), t0);
	d.a.Answer(d.ref, D::allow, 60s, t0);
	d.a.Connected(false);
	CHECK(R::yes == d.Get(Key("A"), t0 + 59s) && R::no == d.Get(Key("A"), t0 + 60s));
	CHECK(d.a.Tick(t0 + 60s) && 0 == d.a.Size());
}

static void Wait()
{
	Asker q(A::EFallback::allow);
	q.Get(Key("A"), t0);
	const auto ref = q.ref;
	CHECK(q.a.Answer(ref, D::wait, 0s, t0 + 1s));
	CHECK(R::waits == q.Get(Key("A"), t0 + 9min) && !q.a.Tick(t0 + 9min));
	CHECK(q.a.Answer(ref, D::wait, 0s, t0 + 9min));		// no longer for that
	CHECK(R::ask == q.Get(Key("A"), t0 + A::kWait));
	CHECK(q.a.Answer(q.ref, D::wait, 0s, t0 + 11min) && q.a.Answer(q.ref, D::deny, 60s, t0 + 12min));
	CHECK(R::no == q.Get(Key("A"), t0 + 12min));
}

static void RevokeAndWait()
{
	// just asked again, then the program needs its time: two different things
	Asker q;
	const auto all = [](const SAccessWho &, char) { return true; };
	q.Get(Key("A"), t0);
	q.a.Answer(q.ref, D::allow, 60s, t0);
	CHECK(q.a.Revoke(all));
	CHECK(R::ask == q.Get(Key("A"), t0) && R::open == q.Get(Key("A"), t0));
	CHECK(q.a.Answer(q.ref, D::wait, 0s, t0));
	CHECK(R::waits == q.Get(Key("A"), t0) && R::waits == q.Get(Key("A"), t0 + 5s));
	CHECK(q.a.Answer(q.ref, D::allow, 60s, t0 + 5s) && R::yes == q.Get(Key("A"), t0 + 5s));
}

static void Auth()
{
	// the owner of an ID and somebody who sends with it
	Asker q;
	const auto owner = Key("1234001", 'S', false, "login"), other = Key("1234001");
	CHECK(R::ask == q.Get(owner, t0));
	q.a.Answer(q.ref, D::allow, 60s, t0);
	CHECK(R::ask == q.Get(other, t0));
	q.a.Answer(q.ref, D::deny, 60s, t0);
	CHECK(R::yes == q.Get(owner, t0) && R::no == q.Get(other, t0));
	CHECK(q.a.Revoke([](const SAccessWho &w, char) { return w.callsign == "1234001"; }) && 0 == q.a.Size());
}

static void Gone()
{
	Asker q(A::EFallback::deny, false);
	CHECK(R::no == q.Get(Key("A"), t0) && 0 == q.a.Size());	// nobody to ask
	q.a.Connected(true);
	CHECK(R::ask == q.Get(Key("A"), t0));
	const auto ref = q.ref;
	q.a.Connected(false);
	CHECK(0 == q.a.Size() && !q.a.Answer(ref, D::allow, 60s, t0));
	q.a.Connected(true);
	CHECK(R::ask == q.Get(Key("A"), t0) && q.ref != ref);
}

static void Revoke()
{
	Asker q;
	for (const char *who : { "A", "B" })
		for (const char module : { 'S', 'T' })
		{
			q.Get(Key(who, module), t0);
			q.a.Answer(q.ref, D::allow, 60s, t0);
		}
	CHECK(q.a.Revoke([](const SAccessWho &w, char m) { return w.callsign == "A" && m == 'S'; }));
	CHECK(!q.a.Revoke([](const SAccessWho &w, char m) { return w.callsign == "A" && m == 'S'; }));
	CHECK(3 == q.a.Size() && R::yes == q.Get(Key("A", 'T'), t0) && R::yes == q.Get(Key("B"), t0));
	CHECK(R::ask == q.Get(Key("A"), t0) && R::no == q.Get(Key("A"), t0 + 2s));	// nor the last one
	// an open question stays, its answer comes after the revoke
	CHECK(R::ask == q.Get(Key("B"), t0 + 60s));
	CHECK(q.a.Revoke([](const SAccessWho &w, char) { return w.callsign == "B"; }));
	CHECK(R::no == q.Get(Key("B"), t0 + 62s) && q.a.Answer(q.ref, D::allow, 60s, t0 + 62s) && R::yes == q.Get(Key("B"), t0 + 62s));
}

static void Limits()
{
	// so many questions at a time; the others are asked later
	Asker q;
	std::vector<uint64_t> refs;
	for (size_t i = 0; i < A::kMaxAsked; i++)
	{
		CHECK(R::ask == q.Get(Key("Q" + std::to_string(i)), t0));
		refs.push_back(q.ref);
	}
	CHECK(R::open == q.Get(Key("LATER"), t0) && A::kMaxAsked == q.a.Size());
	CHECK(q.a.Tick(t0) && !q.a.Tick(t0));
	q.a.Answer(refs[0], D::wait, 0s, t0);
	CHECK(R::ask == q.Get(Key("LATER"), t0));

	// so many entries: an expired one goes first, then the one that ends next
	Asker m;
	for (size_t i = 0; i < A::kMax; i++)
	{
		m.Get(Key("M" + std::to_string(i)), t0);
		m.a.Answer(m.ref, D::allow, std::chrono::seconds(7 == i ? 20 : 8 == i ? 50 : 100), t0);
	}
	CHECK(A::kMax == m.a.Size());
	m.Get(Key("NEW1"), t0 + 30s);
	m.a.Answer(m.ref, D::deny, 100s, t0 + 30s);
	CHECK(A::kMax == m.a.Size() && R::yes == m.Get(Key("M8"), t0 + 30s) && R::no == m.Get(Key("NEW1"), t0 + 30s));
	CHECK(R::ask == m.Get(Key("NEW2"), t0 + 30s) && A::kMax == m.a.Size());
	m.a.Answer(m.ref, D::deny, 100s, t0 + 30s);
	m.a.Connected(false);
	CHECK(R::no == m.Get(Key("M8"), t0 + 30s) && R::no == m.Get(Key("M7"), t0 + 30s) && R::yes == m.Get(Key("M9"), t0 + 30s));
}

int main()
{
	Answers();
	Ttl();
	Timeout();
	Last();
	Wait();
	RevokeAndWait();
	Auth();
	Gone();
	Revoke();
	Limits();
	return g_Failures;
}
