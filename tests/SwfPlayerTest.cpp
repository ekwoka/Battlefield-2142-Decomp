// The Flash player: a hand-built movie (a sprite, a button, a text field
// bound to a variable, frame scripts calling gotoAndStop, attachMovie and
// a registered class), the native registry, and (with $BF2142_GAME_DIR)
// ten seconds of the shipped main menu with its images.
#include "IO/File/ZipArchive.h"
#include "TestMain.h"
#include "UI/Dfm.h"
#include "UI/Player/Draw.h"
#include "UI/Player/Player.h"
#include "UI/Player/Stage.h"
#include "UI/Player/Stencil.h"

#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <string>

using namespace dice::hfe;
using namespace dice::hfe::ui;

namespace {

class Bits {
public:
	std::vector<uint8_t> bytes;

	void ub(int n, uint32_t v)
	{
		for (int i = n - 1; i >= 0; --i) {
			if (m_bit == 0) {
				bytes.push_back(0);
			}
			if ((v >> i) & 1) {
				bytes.back() |= static_cast<uint8_t>(0x80 >> m_bit);
			}
			m_bit = (m_bit + 1) & 7;
		}
	}
	void sb(int n, int32_t v) { ub(n, static_cast<uint32_t>(v) & ((n == 32 ? 0 : 1u << n) - 1)); }
	void align() { m_bit = 0; }
	void u8(uint8_t v)
	{
		align();
		bytes.push_back(v);
	}
	void u16(uint16_t v)
	{
		u8(static_cast<uint8_t>(v));
		u8(static_cast<uint8_t>(v >> 8));
	}
	void u32(uint32_t v)
	{
		u16(static_cast<uint16_t>(v));
		u16(static_cast<uint16_t>(v >> 16));
	}
	void str(const std::string& s)
	{
		align();
		bytes.insert(bytes.end(), s.begin(), s.end());
		bytes.push_back(0);
	}
	void raw(const std::vector<uint8_t>& b)
	{
		align();
		bytes.insert(bytes.end(), b.begin(), b.end());
	}
	void rect(int32_t x0, int32_t x1, int32_t y0, int32_t y1)
	{
		ub(5, 16);
		sb(16, x0);
		sb(16, x1);
		sb(16, y0);
		sb(16, y1);
		align();
	}
	void translate(int32_t x, int32_t y)
	{
		ub(1, 0); // no scale
		ub(1, 0); // no rotation
		ub(5, 20);
		sb(20, x);
		sb(20, y);
		align();
	}

private:
	int m_bit = 0;
};

// Tags with long headers (as long as any).
void tag(std::vector<uint8_t>& out, uint16_t code, const std::vector<uint8_t>& body)
{
	Bits b;
	b.u16(static_cast<uint16_t>(code << 6 | 0x3f));
	b.u32(static_cast<uint32_t>(body.size()));
	b.raw(body);
	out.insert(out.end(), b.bytes.begin(), b.bytes.end());
}

// A tiny AVM1 assembler.
class Asm {
public:
	std::vector<uint8_t> bytes;

	Asm& op(uint8_t code)
	{
		bytes.push_back(code);
		return *this;
	}
	Asm& push(std::initializer_list<const char*> strings)
	{
		std::vector<uint8_t> p;
		for (const char* s : strings) {
			p.push_back(0);
			p.insert(p.end(), s, s + std::strlen(s));
			p.push_back(0);
		}
		return action(0x96, p);
	}
	Asm& pushNumber(int32_t n)
	{
		std::vector<uint8_t> p {7};
		for (int i = 0; i < 4; ++i) {
			p.push_back(static_cast<uint8_t>(n >> (8 * i)));
		}
		return action(0x96, p);
	}
	Asm& pushTrue() { return action(0x96, {5, 1}); }
	Asm& action(uint8_t code, const std::vector<uint8_t>& payload)
	{
		bytes.push_back(code);
		bytes.push_back(static_cast<uint8_t>(payload.size()));
		bytes.push_back(static_cast<uint8_t>(payload.size() >> 8));
		bytes.insert(bytes.end(), payload.begin(), payload.end());
		return *this;
	}
	Asm& get(const char* name) { return push({name}).op(0x1c); }
	// name = <true>
	Asm& setTrue(const char* name)
	{
		push({name});
		pushTrue();
		return op(0x1d);
	}
	// function name(...) { body } as DefineFunction (no parameters).
	Asm& function(const char* name, const Asm& body)
	{
		std::vector<uint8_t> p(name, name + std::strlen(name));
		p.push_back(0);
		p.push_back(0); // no parameters
		p.push_back(0);
		p.push_back(static_cast<uint8_t>(body.bytes.size()));
		p.push_back(static_cast<uint8_t>(body.bytes.size() >> 8));
		action(0x9b, p);
		bytes.insert(bytes.end(), body.bytes.begin(), body.bytes.end());
		return *this;
	}
	Asm& end() { return op(0); }
};

// A 100 x 100 pixel square shape (DefineShape) filled with `rgb`.
std::vector<uint8_t> squareShape(uint16_t id, uint32_t rgb)
{
	Bits b;
	b.u16(id);
	b.rect(0, 2000, 0, 2000);
	b.u8(1); // one fill style
	b.u8(0x00);
	b.u8(static_cast<uint8_t>(rgb >> 16));
	b.u8(static_cast<uint8_t>(rgb >> 8));
	b.u8(static_cast<uint8_t>(rgb));
	b.u8(0); // no line styles
	b.ub(4, 1); // fill bits
	b.ub(4, 0); // line bits
	// Style change: move to 0,0 with fill style 1 on the right.
	b.ub(1, 0);
	b.ub(5, 0x05); // new styles 0, line 0, fill1 1, fill0 0, move 1
	b.ub(5, 1);
	b.sb(1, 0);
	b.sb(1, 0);
	b.ub(1, 1);
	const auto line = [&b](bool vertical, int32_t delta) {
		b.ub(1, 1); // edge
		b.ub(1, 1); // straight
		b.ub(4, 11); // 13 bits
		b.ub(1, 0); // not general
		b.ub(1, vertical ? 1 : 0);
		b.sb(13, delta);
	};
	line(false, 2000);
	line(true, 2000);
	line(false, -2000);
	line(true, -2000);
	b.ub(6, 0); // end
	b.align();
	return b.bytes;
}

std::vector<uint8_t> placeObject(uint16_t depth, uint16_t character, const char* name, int32_t x, int32_t y,
	const std::vector<uint8_t>& clipActions = {})
{
	Bits b;
	uint8_t flags = 0x02 | 0x04; // character, matrix
	if (name) {
		flags |= 0x20;
	}
	if (!clipActions.empty()) {
		flags |= 0x80;
	}
	b.u8(flags);
	b.u16(depth);
	b.u16(character);
	b.translate(x, y);
	if (name) {
		b.str(name);
	}
	if (!clipActions.empty()) {
		b.raw(clipActions);
	}
	return b.bytes;
}

// The test movie, two root frames:
//   characters: 1 red square, 2 sprite "Box" (frame 1: square, stop;
//   frame 2: nothing), 3 a button of the square whose release sets
//   _root.clicked, 4 a text field bound to `score`, 5 sprite "Widget"
//   registered to class Widget (constructor sets this.ready).
//   frame 1: box at depth 1, btn at depth 2 (200,0), field at depth 3;
//   script: box.gotoAndStop(2); seen = box._currentframe;
//   attachMovie("Widget", "w", 5);
//   score = 42; onEnterFrame counts ticks.
std::vector<uint8_t> testMovie()
{
	std::vector<uint8_t> tags;
	tag(tags, 2, squareShape(1, 0xff0000));

	// Sprite 2 "Box": square on frame 1 with stop(); an empty frame 2.
	{
		std::vector<uint8_t> inner;
		tag(inner, 26, placeObject(1, 1, nullptr, 0, 0));
		tag(inner, 12, Asm().op(0x07).end().bytes); // stop
		tag(inner, 1, {});
		tag(inner, 28, {1, 0}); // RemoveObject2 depth 1
		tag(inner, 1, {});
		tag(inner, 0, {});
		Bits b;
		b.u16(2);
		b.u16(2);
		b.raw(inner);
		tag(tags, 39, b.bytes);
	}
	// Button 3: the square in every state; on release, _root.clicked = true.
	{
		Bits records;
		records.u8(0x0f);
		records.u16(1);
		records.u16(1);
		records.translate(0, 0);
		records.ub(1, 0); // cxform: no add
		records.ub(1, 0); // no mult
		records.ub(4, 1);
		records.align();
		records.u8(0); // end of records
		Asm release;
		release.setTrue("_root.clicked").end();
		Bits b;
		b.u16(3);
		b.u8(0);
		b.u16(static_cast<uint16_t>(2 + records.bytes.size()));
		b.raw(records.bytes);
		b.u16(0); // last condition
		b.u8(0x08); // OverDownToOverUp
		b.u8(0x00);
		b.raw(release.bytes);
		tag(tags, 34, b.bytes);
	}
	// Edit text 4: read-only, bound to `score`, initially "0".
	{
		Bits b;
		b.u16(4);
		b.rect(0, 2000, 0, 400);
		b.u8(0x80 | 0x08);
		b.u8(0);
		b.str("score");
		b.str("0");
		tag(tags, 37, b.bytes);
	}
	// Sprite 5 "Widget": one frame with the square.
	{
		std::vector<uint8_t> inner;
		tag(inner, 26, placeObject(1, 1, nullptr, 0, 0));
		tag(inner, 1, {});
		tag(inner, 0, {});
		Bits b;
		b.u16(5);
		b.u16(1);
		b.raw(inner);
		tag(tags, 39, b.bytes);
	}
	{
		Bits b;
		b.u16(2);
		b.u16(2);
		b.str("Box");
		b.u16(5);
		b.str("Widget");
		tag(tags, 56, b.bytes);
	}
	// #initclip for Widget: _global.Widget = function () { this.ready = true; };
	// Object.registerClass("Widget", _global.Widget);
	{
		Asm ctor;
		ctor.push({"this"}).op(0x1c).push({"ready"}).pushTrue().op(0x4f).end();
		Asm init;
		init.push({"_global"}).op(0x1c).push({"Widget"}).function("", ctor).op(0x4f);
		init.push({"_global"}).op(0x1c).push({"Widget"}).op(0x4e);
		init.push({"Widget"}).pushNumber(2).push({"Object"}).op(0x1c).push({"registerClass"}).op(0x52).op(0x17).end();
		Bits b;
		b.u16(5);
		b.raw(init.bytes);
		tag(tags, 59, b.bytes);
	}
	// Frame 1.
	tag(tags, 26, placeObject(1, 2, "box", 0, 0));
	tag(tags, 26, placeObject(2, 3, "btn", 4000, 0));
	tag(tags, 26, placeObject(3, 4, "field", 0, 4000));
	{
		Asm a;
		a.pushNumber(2).pushNumber(1).push({"box"}).op(0x1c).push({"gotoAndStop"}).op(0x52).op(0x17);
		a.push({"seen"}).get("box._currentframe").op(0x1d); // seen = box._currentframe;
		a.pushNumber(5).push({"w", "Widget"}).pushNumber(3).push({"this"}).op(0x1c).push({"attachMovie"}).op(0x52).op(0x17);
		a.push({"score"}).pushNumber(42).op(0x1d);
		a.push({"ticks"}).pushNumber(0).op(0x1d);
		// onEnterFrame = function () { ticks = ticks + 1; };
		Asm count;
		count.push({"_root.ticks"}).get("_root.ticks").pushNumber(1).op(0x47).op(0x1d).end();
		a.push({"this"}).op(0x1c).push({"onEnterFrame"}).function("", count).op(0x4f);
		a.op(0x07).end(); // stop
		tag(tags, 12, a.bytes);
	}
	tag(tags, 1, {});
	tag(tags, 1, {});
	tag(tags, 0, {});

	Bits header;
	header.raw({'F', 'W', 'S', 7, 0, 0, 0, 0});
	header.rect(0, 1024 * 20, 0, 768 * 20);
	header.u16(30 << 8);
	header.u16(2);
	std::vector<uint8_t> movie = header.bytes;
	movie.insert(movie.end(), tags.begin(), tags.end());
	const uint32_t size = static_cast<uint32_t>(movie.size());
	for (int i = 0; i < 4; ++i) {
		movie[4 + static_cast<size_t>(i)] = static_cast<uint8_t>(size >> (8 * i));
	}
	return movie;
}

std::string text(Player& player, const std::string& path)
{
	const avm1::Value v = player.evaluate(path);
	return v.isString() ? v.asString() : v.isNumber() ? avm1::numberToString(v.asNumber()) : std::string();
}

} // namespace

TEST(SwfPlayer_SyntheticMovie)
{
	Player player;
	std::string error;
	CHECK(player.load(testMovie(), &error));
	if (!error.empty()) {
		std::fprintf(stderr, "load: %s\n", error.c_str());
	}
	CHECK(player.scriptErrors().empty());
	for (const std::string& e : player.scriptErrors()) {
		std::fprintf(stderr, "script error: %s\n", e.c_str());
	}
	// gotoAndStop(2) is queued (gameswf 0x100cf5b0): the script that asked
	// still saw frame 1, the box was on frame 2 (its square removed) once
	// the script returned.
	CHECK(text(player, "seen") == "1");
	CHECK(text(player, "box._currentframe") == "2");
	CHECK(player.evaluate("box").isObject());
	// attachMovie made a Widget, constructed by its registered class.
	CHECK(player.evaluate("w").isObject());
	CHECK(avm1::toBoolean(player.evaluate("w.ready")));
	CHECK(text(player, "w._name") == "w");
	// Frame 1's own script stopped the root.
	player.advance(0.5);
	CHECK(text(player, "_currentframe") == "1");
	// onEnterFrame ran once per tick (15 ticks in half a second).
	if (text(player, "ticks") != "15") { std::fprintf(stderr, "ticks = %s\n", text(player, "ticks").c_str()); CHECK(false); }
	// The field shows its variable.
	CHECK(text(player, "field.text") == "42");
	// Drawn: the button's square and the widget's (the box's is gone).
	const MenuFrame frame = player.frame();
	CHECK(frame.width == 1024 && frame.height == 768);
	CHECK(frame.batches.size() == 2);
	// Clicking the button (at 200..300, 0..100) runs its release action.
	CHECK(!player.evaluate("clicked").isBoolean());
	player.mouseMove(250, 50);
	CHECK(player.handCursor());
	player.mouseDown();
	player.mouseUp();
	CHECK(avm1::toBoolean(player.evaluate("clicked")));
	// Outside it nothing is clickable.
	player.mouseMove(600, 600);
	CHECK(!player.handCursor());
	// Script display properties.
	player.interpreter()->setMember(player.evaluate("w"), "_x", avm1::Value(300));
	CHECK(text(player, "w._x") == "300");
	CHECK(text(player, "w._width") == "100");
	CHECK(player.dumpDisplayList().find("clip #5 w") != std::string::npos);
}

// gameswf queues every goto (0x100cf5b0) and, taking the queue (0x100cfa40),
// goes to its first frame and skips the entries after it equal to it: so
// frames 1,1,2,2,1 are gone to as 1,2,1. The rewrite drops the repeats as
// they are queued, and (not in retail) keeps only the last 64 of a script
// that alternates frames in a loop, still ending on the last one asked for.
TEST(SwfPlayer_QueuedFramesDropRepeatsAndAreCapped)
{
	Player player;
	CHECK(player.load(testMovie()));
	auto* box = dynamic_cast<player::Clip*>(player.evaluate("box").asObject().get());
	CHECK(box != nullptr);
	if (!box) {
		return;
	}
	CHECK(box->frameCount() == 2 && box->queuedFrames.empty());
	for (int frame : {0, 0, 1, 1, 0}) {
		player.queueFrame(*box, frame, false);
	}
	CHECK((box->queuedFrames == std::vector<int> {0, 1, 0}));
	player.applyQueuedFrames(*box);
	CHECK(box->queuedFrames.empty() && box->frame == 0);
	// gotoAndStop(i % 2 + 1) for i below 100000.
	for (int i = 0; i < 100000; ++i) {
		player.queueFrame(*box, i % 2, false);
	}
	CHECK(box->queuedFrames.size() == Player::kMaxQueuedFrames);
	CHECK(box->queuedFrames.front() == 0 && box->queuedFrames.back() == 1);
	player.applyQueuedFrames(*box);
	CHECK(box->queuedFrames.empty() && box->frame == 1);
	CHECK(text(player, "box._currentframe") == "2");
}

namespace {

// A movie whose sprite "pages" shows one symbol (sprite 7) at depth 1 on
// two pages: frame 1 places it as "first" at x 0, frame 2 removes it and
// places it again as "second" at x 100, frame 3 adds nothing. Each
// placement's onClipEvent(load) sets the clip's `label` to its name. (The
// menu's login clip places one button symbol at the same depth on its
// login and terms pages like this.)
std::vector<uint8_t> pagesMovie()
{
	const auto labelOnLoad = [](const char* label) {
		Asm a;
		a.push({"label", label}).op(0x1d).end();
		Bits b;
		b.u16(0); // reserved
		b.u32(kClipEventLoad);
		b.u32(kClipEventLoad);
		b.u32(static_cast<uint32_t>(a.bytes.size()));
		b.raw(a.bytes);
		b.u32(0);
		return b.bytes;
	};
	std::vector<uint8_t> tags;
	tag(tags, 2, squareShape(1, 0xff0000));
	{
		std::vector<uint8_t> inner;
		tag(inner, 26, placeObject(1, 1, nullptr, 0, 0));
		tag(inner, 1, {});
		tag(inner, 0, {});
		Bits b;
		b.u16(7);
		b.u16(1);
		b.raw(inner);
		tag(tags, 39, b.bytes);
	}
	{
		std::vector<uint8_t> inner;
		tag(inner, 26, placeObject(1, 7, "first", 0, 0, labelOnLoad("first")));
		tag(inner, 12, Asm().op(0x07).end().bytes); // stop
		tag(inner, 1, {});
		tag(inner, 28, {1, 0}); // RemoveObject2 depth 1
		tag(inner, 26, placeObject(1, 7, "second", 2000, 0, labelOnLoad("second")));
		tag(inner, 1, {});
		tag(inner, 1, {});
		tag(inner, 0, {});
		Bits b;
		b.u16(8);
		b.u16(3);
		b.raw(inner);
		tag(tags, 39, b.bytes);
	}
	tag(tags, 26, placeObject(1, 8, "pages", 0, 0));
	tag(tags, 1, {});
	tag(tags, 0, {});

	Bits header;
	header.raw({'F', 'W', 'S', 7, 0, 0, 0, 0});
	header.rect(0, 1024 * 20, 0, 768 * 20);
	header.u16(30 << 8);
	header.u16(1);
	std::vector<uint8_t> movie = header.bytes;
	movie.insert(movie.end(), tags.begin(), tags.end());
	const uint32_t size = static_cast<uint32_t>(movie.size());
	for (int i = 0; i < 4; ++i) {
		movie[4 + static_cast<size_t>(i)] = static_cast<uint8_t>(size >> (8 * i));
	}
	return movie;
}

} // namespace

// SwiffPlayer's backward goto (0x100d05a0) keeps an object only when the
// same PlaceObject tag placed it at both frames. The same symbol placed at
// that depth by another tag comes back as a new object with that tag's
// name, position and onClipEvent(load); a goto between two frames of one
// placement keeps the object.
TEST(SwfPlayer_BackwardGotoReplacesAnotherPlacement)
{
	Player player;
	CHECK(player.load(pagesMovie()));
	player.tick();
	player.tick();
	auto* pages = dynamic_cast<player::Clip*>(player.evaluate("pages").asObject().get());
	CHECK(pages != nullptr);
	if (!pages) {
		return;
	}
	CHECK(text(player, "pages.first.label") == "first");

	player.gotoFrame(*pages, 1, false);
	player.tick();
	const auto second = pages->childAt(1);
	CHECK(second && second->name == "second");
	CHECK(text(player, "pages.second.label") == "second");
	CHECK(text(player, "pages.second._x") == "100");

	// Frame 3 back to frame 2: the same placement, the same object.
	player.gotoFrame(*pages, 2, false);
	player.gotoFrame(*pages, 1, false);
	player.tick();
	CHECK(pages->childAt(1) == second);

	// Back to frame 1: "first" again, a new object from frame 1's tag.
	player.gotoFrame(*pages, 0, false);
	player.tick();
	const auto first = pages->childAt(1);
	CHECK(first && first != second && first->name == "first");
	CHECK(second->removed);
	CHECK(text(player, "pages.first.label") == "first");
	CHECK(text(player, "pages.first._x") == "0");
	CHECK(player.evaluate("pages.second").isUndefined());
	CHECK(player.scriptErrors().empty());
}

// Masks cut triangles to a rectangle, interpolating what they carry.
TEST(SwfPlayer_MaskClipping)
{
	const auto vertex = [](float x, float y) {
		MenuVertex v {x, y, x / 100, y / 100, {1, 1, 1, 1}, {0, 0, 0, 0}};
		return v;
	};
	std::vector<MenuBatch> batches(2);
	batches[0].vertices = {vertex(0, 0), vertex(100, 0), vertex(0, 100)};
	batches[1].vertices = {vertex(200, 200), vertex(300, 200), vertex(200, 300)};
	clipBatches(batches, 0, 0, 0, 50, 50);
	CHECK(batches.size() == 1); // the second lies outside
	double area = 0;
	bool uvFollow = true;
	const auto& v = batches[0].vertices;
	for (size_t i = 0; i + 2 < v.size(); i += 3) {
		area += std::abs((v[i + 1].x - v[i].x) * (v[i + 2].y - v[i].y) - (v[i + 2].x - v[i].x) * (v[i + 1].y - v[i].y)) / 2;
	}
	for (const MenuVertex& p : v) {
		uvFollow &= std::abs(p.u - p.x / 100) < 1e-4f && p.x <= 50 && p.y <= 50;
	}
	CHECK(std::abs(area - 2500) < 0.5);
	CHECK(uvFollow);
}

namespace {

MenuBatch quad(float x0, float y0, float x1, float y1)
{
	const auto v = [](float x, float y) {
		MenuVertex m {x, y, x / 100, y / 100, {1, 1, 1, 1}, {0, 0, 0, 0}};
		return m;
	};
	MenuBatch b;
	b.vertices = {v(x0, y0), v(x1, y0), v(x1, y1), v(x0, y0), v(x1, y1), v(x0, y1)};
	return b;
}

double area(const std::vector<MenuBatch>& batches)
{
	double a = 0;
	for (const MenuBatch& batch : batches) {
		const auto& v = batch.vertices;
		for (size_t i = 0; i + 2 < v.size(); i += 3) {
			a += std::abs((v[i + 1].x - v[i].x) * (v[i + 2].y - v[i].y) - (v[i + 2].x - v[i].x) * (v[i + 1].y - v[i].y)) / 2;
		}
	}
	return a;
}

} // namespace

// Masks as the game's stencil (begin/end submit, disable): what a mask
// draws is not shown, what follows shows only where the stencil equals the
// level, by the mask's shape and not its box.
TEST(SwfPlayer_StencilMasks)
{
	Stencil stencil;
	stencil.setCpu(true); // the exact geometry path (the renderer has the GPU one)
	std::vector<MenuBatch> out;
	stencil.reset();
	// A triangular mask (drawn twice: overlap does not count twice at level 1).
	stencil.beginSubmit(out);
	MenuBatch triangle;
	triangle.vertices = {{0, 0, 0, 0, {1, 1, 1, 1}, {}}, {100, 0, 0, 0, {1, 1, 1, 1}, {}}, {0, 100, 0, 0, {1, 1, 1, 1}, {}}};
	out.push_back(triangle);
	out.push_back(triangle);
	stencil.endSubmit(out);
	CHECK(out.empty()); // colour writes off
	out.push_back(quad(0, 0, 100, 100));
	stencil.disable(out);
	CHECK(std::abs(area(out) - 5000) < 0.5);
	bool uvFollow = true;
	for (const MenuVertex& v : out[0].vertices) {
		uvFollow &= std::abs(v.u - v.x / 100) < 1e-4f && v.x + v.y <= 100.01f;
	}
	CHECK(uvFollow);
	// After disable nothing is cut.
	out.clear();
	stencil.flush(out);
	out.push_back(quad(0, 0, 100, 100));
	stencil.flush(out);
	CHECK(std::abs(area(out) - 10000) < 0.5);
	// Nested: the inner level shows where both masks drew; after the inner
	// disable the test is off (as RendDX9.dll leaves it) and the level drops.
	out.clear();
	stencil.reset();
	stencil.beginSubmit(out);
	out.push_back(quad(0, 0, 100, 100));
	stencil.endSubmit(out);
	stencil.beginSubmit(out);
	out.push_back(quad(50, 50, 150, 150));
	stencil.endSubmit(out);
	CHECK(stencil.level() == 2);
	out.push_back(quad(0, 0, 200, 200));
	stencil.disable(out);
	CHECK(std::abs(area(out) - 2500) < 0.5);
	out.push_back(quad(0, 0, 10, 10));
	stencil.disable(out);
	CHECK(stencil.level() == 0 && std::abs(area(out) - 2600) < 0.5);
	// A new first level clears the stencil.
	out.clear();
	stencil.beginSubmit(out);
	out.push_back(quad(300, 300, 310, 310));
	stencil.endSubmit(out);
	out.push_back(quad(0, 0, 200, 200));
	stencil.disable(out);
	CHECK(out.empty());
}

TEST(SwfPlayer_Natives)
{
	Player player;
	NativeRegistry& natives = player.natives();
	CHECK(natives.has("dice.bf2.Profile", "loginOnlineAccount"));
	CHECK(natives.slotType("dice.bf2.List", "m_rowCount") == NativeSlot::Getter);
	CHECK(natives.objects().size() == 23);
	natives.setFunction("dice.bf2.Client", "getPlayerName", [](avm1::Interpreter&, const std::vector<avm1::Value>& args) {
		return avm1::Value("Tester" + std::to_string(args.size()));
	});
	natives.setLocalizer([](const std::string& key) { return key == "HELLO" ? std::string("Hello") : key; });
	natives.setListRows("serverList", {{"Alpha", "32"}, {"Bravo", "16"}, {"Charlie", "64"}});
	CHECK(player.load(testMovie()));
	avm1::Interpreter& vm = *player.interpreter();
	const auto run = [&](const std::string& path, const std::string& method, std::vector<avm1::Value> args) {
		return vm.callMember(player.evaluate(path), method, std::move(args));
	};
	const avm1::Value global(vm.global());
	const avm1::Value bf2 = vm.getMember(vm.getMember(global, "dice"), "bf2");
	const auto call = [&](const char* object, const char* member, std::vector<avm1::Value> args) {
		return vm.callMember(vm.getMember(bf2, object), member, std::move(args));
	};
	(void)run;
	CHECK(vm.toString(call("Client", "getPlayerName", {avm1::Value(1)})) == "Tester1");
	CHECK(vm.toString(call("Locale", "getString", {avm1::Value("HELLO")})) == "Hello");
	CHECK(vm.toString(call("Locale", "getLanguage", {})) == "English");
	CHECK(call("Profile", "isOnline", {}).isUndefined());
	call("Profile", "isOnline", {});
	CHECK(natives.unboundCalls().size() == 1 && natives.unboundCalls()[0] == "dice.bf2.Profile.isOnline");
	CHECK(natives.calls().size() >= 4);

	// A list filling a holder's rows: rows "0" and "1" with cells.
	avm1::Value holder = vm.callMember(player.root(), "createEmptyMovieClip", {avm1::Value("holder"), avm1::Value(10)});
	for (int row = 0; row < 2; ++row) {
		avm1::Value clip = vm.callMember(holder, "createEmptyMovieClip", {avm1::Value(std::to_string(row)), avm1::Value(row)});
		vm.callMember(clip, "createTextField", {avm1::Value("cell0"), avm1::Value(0), avm1::Value(0), avm1::Value(0), avm1::Value(100),
												avm1::Value(20)});
	}
	const avm1::Value listClass = vm.getMember(bf2, "List");
	const avm1::Value list = vm.constructWith(listClass, {holder, avm1::Value("serverList"), avm1::Value("a b")});
	CHECK(list.isObject());
	CHECK(avm1::toBoolean(vm.callMember(list, "fillList", {avm1::Value(true)})));
	CHECK(vm.toNumber(vm.getMember(list, "m_rowCount")) == 3);
	CHECK(text(player, "holder.1.cell0.text") == "Bravo");
	// The scroll pane's thumb takes the answer as a fraction of the scrollable rows (3 rows, 2 shown).
	CHECK(vm.toNumber(vm.callMember(list, "scrollDown", {})) == 1.0);
	CHECK(vm.toNumber(vm.callMember(list, "scrollUp", {})) == 0.0);
	CHECK(vm.toNumber(vm.callMember(list, "scrollPercent", {avm1::Value(1.0)})) == 1.0);
	CHECK(text(player, "holder.0.cell0.text") == "Bravo");
	CHECK(vm.toNumber(vm.getMember(list, "m_firstIndex")) == 1);
	vm.callMember(list, "sortList", {avm1::Value(1), avm1::Value(false)});
	CHECK(text(player, "holder.0.cell0.text") == "Alpha"); // 64, 32, 16 from the second row
	CHECK(player.scriptErrors().empty());
}

// DICE's additions to gameswf that the shipped menus use: a text field's
// _focus, tabIndex (Tab / Shift+Tab, Logic.enableTab), restrict and
// _maxrows (0x100beb00 / 0x100c1950 / 0x100c2270), and a clip's
// onDoublePress for the second press of a double click (0x100cecb0).
TEST(SwfPlayer_DiceTextFieldsAndDoublePress)
{
	Player player;
	CHECK(player.load(testMovie()));
	avm1::Interpreter& vm = *player.interpreter();
	const avm1::Value root(player.root());
	std::map<std::string, int> calls;
	const auto counter = [&](const avm1::Value& object, const std::string& name, const std::string& key) {
		vm.defineMethod(object.object(), name, [&calls, key](avm1::Interpreter&, avm1::CallArgs&) -> avm1::Value {
			++calls[key];
			return avm1::Value();
		});
	};
	std::vector<avm1::Value> fields;
	for (int i = 0; i < 3; ++i) {
		const std::string name = std::string(1, static_cast<char>('a' + i));
		vm.callMember(root, "createTextField", {avm1::Value(name), avm1::Value(20 + i), avm1::Value(0), avm1::Value(400 + 30 * i),
												avm1::Value(200), avm1::Value(20)});
		const avm1::Value field = player.evaluate(name);
		CHECK(field.isObject());
		vm.setMember(field, "type", avm1::Value("input"));
		vm.setMember(field, "tabIndex", avm1::Value(i + 1));
		counter(field, "onSetFocus", name + ".onSetFocus");
		fields.push_back(field);
	}
	CHECK(vm.toNumber(player.evaluate("b.tabIndex")) == 2);
	// An edit text as a value is its text (the create page passes the field to
	// ServerSettings.setServerName / setPassword); a clip stays its path.
	vm.callMember(root, "createTextField", {avm1::Value("name"), avm1::Value(30), avm1::Value(0), avm1::Value(500), avm1::Value(200),
											avm1::Value(20)});
	vm.setMember(player.evaluate("name"), "text", avm1::Value("LanTest"));
	CHECK(vm.toString(player.evaluate("name")) == "LanTest");
	CHECK(vm.toString(root) == "_level0");
	// _focus = true takes the focus without onSetFocus; _focus reads it.
	vm.setMember(fields[0], "_focus", avm1::Value(true));
	CHECK(avm1::toBoolean(player.evaluate("a._focus")) && !avm1::toBoolean(player.evaluate("b._focus")));
	CHECK(calls["a.onSetFocus"] == 0);
	// Tab: the next index, with onSetFocus; from the last one, round to the first.
	player.keyDown(9, 9);
	player.keyUp(9);
	CHECK(avm1::toBoolean(player.evaluate("b._focus")) && calls["b.onSetFocus"] == 1);
	player.keyDown(9, 9);
	player.keyUp(9);
	player.keyDown(9, 9);
	player.keyUp(9);
	CHECK(avm1::toBoolean(player.evaluate("a._focus")));
	// Shift+Tab: the previous one, round to the last.
	player.keyDown(16);
	player.keyDown(9, 9);
	player.keyUp(9);
	player.keyUp(16);
	CHECK(avm1::toBoolean(player.evaluate("c._focus")));
	// Logic.enableTab(false): Tab stays in the field.
	vm.callMember(vm.getMember(vm.getMember(vm.getMember(avm1::Value(vm.global()), "dice"), "bf2"), "Logic"), "enableTab",
		{avm1::Value(false)});
	player.keyDown(9, 9);
	player.keyUp(9);
	CHECK(avm1::toBoolean(player.evaluate("c._focus")));
	player.setTabEnabled(true);
	// _focus = false drops it.
	vm.setMember(fields[2], "_focus", avm1::Value(false));
	CHECK(player.focus() == nullptr);
	// restrict: only its characters are typed; it reads as "".
	vm.setMember(fields[0], "restrict", avm1::Value("0123 456789"));
	CHECK(text(player, "a.restrict").empty());
	vm.setMember(fields[0], "_focus", avm1::Value(true));
	for (const char c : std::string("x5 y7")) {
		player.keyDown(std::toupper(c), static_cast<uint32_t>(c));
		player.keyUp(std::toupper(c));
	}
	CHECK(text(player, "a.text") == "57");
	// _maxrows 2: a multiline field takes one line break.
	vm.setMember(fields[1], "multiline", avm1::Value(true));
	vm.setMember(fields[1], "_maxrows", avm1::Value(2));
	vm.setMember(fields[1], "_focus", avm1::Value(true));
	for (int i = 0; i < 3; ++i) {
		player.keyDown(13, 13);
		player.keyUp(13);
	}
	CHECK(text(player, "b.text") == "\n");

	// Double presses on the widget clip (0..100, 0..100).
	const avm1::Value w = player.evaluate("w");
	counter(w, "onPress", "press");
	counter(w, "onDoublePress", "double");
	counter(w, "onRelease", "release");
	player.mouseMove(50, 50);
	const auto click = [&] {
		player.mouseDown();
		player.advance(1.0 / 30);
		player.mouseUp();
		player.advance(1.0 / 30);
	};
	click();
	CHECK(calls["press"] == 1 && calls["double"] == 0 && calls["release"] == 1);
	click(); // the second press of the pair: onDoublePress alone, then a release
	CHECK(calls["press"] == 1 && calls["double"] == 1 && calls["release"] == 2);
	click(); // a third press starts a new pair
	CHECK(calls["press"] == 2 && calls["double"] == 1);
	player.advance(0.6);
	click(); // too late for a pair
	CHECK(calls["press"] == 3 && calls["double"] == 1);
	player.mouseMove(53, 50);
	click(); // too far for a pair
	CHECK(calls["press"] == 4 && calls["double"] == 1);
	CHECK(player.scriptErrors().empty());
}

// Ten seconds of the shipped main menu: no script errors, the login page
// drawn, images loaded from Menu_client.zip, and the natives it calls.
TEST(SwfPlayer_MainMenu)
{
	const char* gameDir = std::getenv("BF2142_GAME_DIR");
	if (!gameDir) {
		return;
	}
	const std::string mod = std::string(gameDir) + "/mods/bf2142/";
	const auto server = io::ZipArchive::open(mod + "Menu_server.zip");
	const auto client = io::ZipArchive::open(mod + "Menu_client.zip");
	CHECK(server && client);
	std::vector<uint8_t> dfm;
	if (!server || !client || !server->read("External/FlashMenu/mainMenu.dfm", dfm)) {
		CHECK(false);
		return;
	}
	Player player;
	size_t images = 0;
	player.setFileReader([&](const std::string& path, std::vector<uint8_t>& out) {
		const bool ok = client->read("External/FlashMenu/" + path, out);
		images += ok ? 1 : 0;
		return ok;
	});
	std::string error;
	CHECK(player.loadDfm(dfm, &error));
	for (int i = 0; i < 300; ++i) {
		player.tick();
	}
	for (const std::string& e : player.scriptErrors()) {
		std::fprintf(stderr, "mainMenu script error: %s\n", e.c_str());
	}
	CHECK(player.scriptErrors().empty());
	// The root stops at "login" (frame 14) and the login page shows.
	CHECK(text(player, "_currentframe") == "14");
	CHECK(avm1::toBoolean(player.evaluate("login._visible")));
	CHECK(text(player, "login.HEADER_accountname.m_mcLabel.labelTextField.text") == "HEADER_ACCOUNTNAME");
	const MenuFrame frame = player.frame();
	CHECK(frame.batches.size() > 20);
	CHECK(images > 10);
	// Stable: another second changes nothing in the display list.
	const std::string before = player.dumpDisplayList();
	for (int i = 0; i < 30; ++i) {
		player.tick();
	}
	CHECK(player.dumpDisplayList() == before);
	// Typing into the account field and pressing LOGIN asks the profile natives.
	const auto clickables = player.clickables();
	CHECK(clickables.size() >= 5);
	for (const auto& c : clickables) {
		if (c.target == "_level0.login.mcAccountName.mcInput.inputField") {
			player.mouseMove(c.x + 5, c.y + 5);
			player.mouseDown();
			player.mouseUp();
			for (char ch : std::string("Tester")) {
				player.keyDown(std::toupper(static_cast<unsigned char>(ch)), static_cast<uint8_t>(ch));
				player.keyUp(std::toupper(static_cast<unsigned char>(ch)));
			}
		}
	}
	CHECK(text(player, "login.mcAccountName.mcInput.inputField.text") == "Tester");
	player.natives().clearCalls();
	for (const auto& c : clickables) {
		if (c.target == "_level0.login.btnLogin") {
			player.mouseMove(c.x + c.width / 2, c.y + c.height / 2);
			player.mouseDown();
			player.mouseUp();
		}
	}
	bool askedProfile = false;
	for (const NativeCall& call : player.natives().calls()) {
		askedProfile |= call.object == "dice.bf2.Profile";
	}
	CHECK(askedProfile);
	CHECK(player.scriptErrors().empty());
	std::fprintf(stderr, "mainMenu: %zu batches, %zu images, unbound natives called:", frame.batches.size(), images);
	for (const std::string& name : player.natives().unboundCalls()) {
		std::fprintf(stderr, " %s", name.c_str());
	}
	std::fprintf(stderr, "\n");
}

// A movie in a clip (loadMovie of "?name.bik", the menu's Titan tutorial):
// the host's video source opened, its first picture at once, the next ones
// as time passes, gone again with unloadMovie.
TEST(SwfPlayer_VideoClip)
{
	struct FakeVideo : VideoSource {
		double time = 0;
		int shown = -1;
		bool advance(double seconds, MenuImage& frame) override
		{
			time += seconds;
			const int due = static_cast<int>(time * 10); // 10 pictures a second
			if (due == shown || shown >= 4) {
				return false;
			}
			shown = std::min(due, 4);
			frame.width = 32;
			frame.height = 16;
			frame.rgba.assign(32 * 16 * 4, static_cast<uint8_t>(shown * 50));
			return true;
		}
		bool finished() const override { return shown >= 4; }
	};
	Player player;
	std::string error;
	CHECK(player.load(testMovie(), &error));
	std::string opened;
	player.setVideoOpener([&opened](const std::string& url) -> std::shared_ptr<VideoSource> {
		opened = url;
		return url == "?titan_tutorial.bik" ? std::make_shared<FakeVideo>() : nullptr;
	});
	avm1::Interpreter& vm = player.vm();
	vm.callMember(player.evaluate("_root"), "createEmptyMovieClip", {avm1::Value("tutorial"), avm1::Value(50)});
	const avm1::Value clip = player.evaluate("tutorial");
	CHECK(clip.isObject());
	vm.callMember(clip, "loadMovie", {avm1::Value("?titan_tutorial.bik")});
	CHECK(opened == "?titan_tutorial.bik");
	CHECK(text(player, "tutorial._width") == "32");
	const auto picture = [&player]() -> int {
		for (const MenuBatch& batch : player.frame().batches) {
			if (batch.image && batch.image->width == 32) {
				return batch.image->rgba[0];
			}
		}
		return -1;
	};
	CHECK(picture() == 0);
	player.advance(0.25);
	CHECK(picture() == 100); // picture 2 at 0.25 s
	player.advance(1.0);
	CHECK(picture() == 200); // the last one stays
	// A movie that cannot be opened leaves the clip as it was.
	vm.callMember(player.evaluate("_root"), "createEmptyMovieClip", {avm1::Value("other"), avm1::Value(51)});
	vm.callMember(player.evaluate("other"), "loadMovie", {avm1::Value("?missing.bik")});
	CHECK(text(player, "other._width") == "0");
	vm.callMember(clip, "unloadMovie", {});
	CHECK(picture() == -1);
}
