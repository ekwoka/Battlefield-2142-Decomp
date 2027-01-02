// The in-game console window (ConsoleWindow): retail MainConsole's typing, history, paging and completion.
#include "Console/Console.h"
#include "Console/ConsoleWindow.h"
#include "TestMain.h"

#include <string>
#include <vector>

using dice::hfe::Console;
namespace ConsoleAccess = dice::hfe::ConsoleAccess;
using dice::hfe::ConsoleMethod;
using dice::hfe::ConsoleWindow;

namespace {

void typeLine(ConsoleWindow& window, Console& console, const std::string& text, bool enter = true)
{
	for (const char c : text) {
		window.type(c, console);
	}
	if (enter) {
		window.type('\r', console);
	}
}

void addMethod(Console& console, const std::string& name, std::string result, uint32_t access = ConsoleAccess::Anyone)
{
	ConsoleMethod m;
	m.name = name;
	m.access = access;
	m.maxArgs = 1;
	m.invoke = [result](const std::vector<std::string>&) { return result; };
	console.registerMethod(m);
}

} // namespace

TEST(ConsoleWindow_PrintSplitsAndWraps)
{
	ConsoleWindow w;
	w.print("one\n\ntwo\n");
	CHECK(w.output().size() == 2 && w.output()[0] == "one" && w.output()[1] == "two");
	w.print(std::string(130, 'x'));
	// 0x00671c20: the first piece holds 129 characters, the rest follows after a space.
	CHECK(w.output().size() == 4 && w.output()[2].size() == 129 && w.output()[3] == " x");
	for (int i = 0; i < 1100; ++i) {
		w.print("l" + std::to_string(i));
	}
	CHECK(w.output().size() == ConsoleWindow::kMaxLines && w.output().back() == "l1099");
}

TEST(ConsoleWindow_RunPrintsEchoResultAndErrors)
{
	Console console;
	addMethod(console, "game.thing", "42");
	ConsoleWindow w;
	typeLine(w, console, "game.thing");
	CHECK(w.output().size() == 2 && w.output()[0] == "> game.thing" && w.output()[1] == "42");
	typeLine(w, console, "nothing.here");
	CHECK(w.output().back() == "Error: Unknown object or method!");
	typeLine(w, console, "echo a b");
	CHECK(w.output().back() == "Echo: ab");
	typeLine(w, console, "run missingfile");
	CHECK(w.output().back() == "> run missingfile"); // "run" errors are not printed
	CHECK(w.input().empty());
	// A script-only method is refused at the console.
	addMethod(console, "game.scriptOnly", "x", ConsoleAccess::Script);
	typeLine(w, console, "game.scriptOnly");
	CHECK(w.output().back() == "Error: Unauthorised method!");
}

TEST(ConsoleWindow_EditingKeys)
{
	Console console;
	ConsoleWindow w;
	typeLine(w, console, "abc", false);
	w.type('\b', console);
	CHECK(w.input() == "ab");
	w.type(0x7f, console);
	CHECK(w.input().empty());
	w.type('\b', console); // nothing to remove
	typeLine(w, console, std::string(200, 'y'), false);
	CHECK(w.input().size() == ConsoleWindow::kLineWidth);
}

TEST(ConsoleWindow_HistoryWalk)
{
	Console console;
	ConsoleWindow w;
	typeLine(w, console, "a");
	typeLine(w, console, "b");
	typeLine(w, console, "b"); // the last entry again: not added
	typeLine(w, console, "");  // empty: not added
	typeLine(w, console, "c");
	w.type(0x10, console); // up: the newest
	CHECK(w.input() == "c");
	w.type(0x10, console);
	CHECK(w.input() == "b");
	w.type(0x10, console);
	CHECK(w.input() == "a");
	w.type(0x10, console); // wraps to the newest
	CHECK(w.input() == "c");
	w.type(0x0e, console); // down from the newest wraps to the oldest
	CHECK(w.input() == "a");
	w.type('x', console); // another key ends the walk: up starts at the newest again
	w.type(0x10, console);
	CHECK(w.input() == "c");
	w.type(0x7f, console);
	for (int i = 0; i < 40; ++i) {
		typeLine(w, console, "h" + std::to_string(i));
	}
	w.type(0x0e, console); // down from the start: entry 1 of the 30 kept (h10 is entry 0)
	CHECK(w.input() == "h11");
}

TEST(ConsoleWindow_LinesAndPaging)
{
	Console console;
	ConsoleWindow w;
	for (int i = 0; i < 40; ++i) {
		w.print("l" + std::to_string(i));
	}
	typeLine(w, console, "typed", false);
	std::vector<std::string> shown = w.lines(20);
	CHECK(shown.size() == 20 && shown.front() == "l21" && shown[18] == "l39" && shown.back() == "> typed");
	w.type(0x02, console); // a page back
	shown = w.lines(20);
	CHECK(shown.size() == 20 && shown.front() == "l13" && shown[17] == "l30");
	CHECK(shown[18].find("+++") == 0 && shown.back() == "> typed");
	for (int i = 0; i < 10; ++i) {
		w.type(0x02, console); // 40 lines: 5 pages, so at most 4 back
	}
	CHECK(w.lines(20).front() == "l0");
	w.type(0x06, console);
	CHECK(w.lines(20).front() == "l0"); // 3 back: 40 - 24 - 19 < 0
	w.type('z', console); // typing returns to the end
	CHECK(w.lines(20).front() == "l21");
	ConsoleWindow few;
	few.print("only");
	shown = few.lines(20);
	CHECK(shown.size() == 2 && shown[0] == "only" && shown[1] == "> ");
}

TEST(ConsoleWindow_TabCompletesMethods)
{
	Console console;
	addMethod(console, "renderer.drawFps", "");
	addMethod(console, "renderer.drawHud", "");
	addMethod(console, "game.sayAll", "");
	addMethod(console, "game.hidden", "", ConsoleAccess::Script);
	ConsoleWindow w;
	typeLine(w, console, "REN", false);
	w.type('\t', console);
	CHECK(w.input() == "renderer.draw"); // the common start, in the method's own case
	CHECK(w.output().empty());
	w.type('\t', console); // again, unchanged: list the matches
	CHECK(w.output().size() == 3 && w.output()[0] == "> renderer.draw" && w.output()[1] == "renderer.drawFps");
	w.type('F', console);
	w.type('\t', console);
	CHECK(w.input() == "renderer.drawFps ");
	w.type(0x7f, console);
	typeLine(w, console, "game.h", false);
	w.type('\t', console);
	CHECK(w.input() == "game.h"); // script-only methods are not offered
}
