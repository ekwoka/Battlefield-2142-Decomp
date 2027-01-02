// The in-game console window (the "MainConsole" object's interactive side,
// BF2142.exe 1.51, vtable 0x0098dc80): what c_GIToggleConsole (~) opens.
//
// Its text buffer (print 0x00671c20, slot 0x10): output split at newlines,
// lines over 128 characters wrapped (each piece after the first starts with a
// space), blank pieces dropped, the oldest of 1024 lines dropped first.
//
// Typed characters (0x00675e50, slot 0x14; the window procedure queues
// WM_CHAR codes in a 256-byte ring, 0x00401000, which the frame feeds in
// while the window is open, 0x00435dc0, skipping 0xa7 '§'):
//   '\r'           run the line: added to the history (not empty, not the
//                  last entry again; 30 kept), echoed as "> line", executed
//                  with user access, its result printed: the output, "Error:
//                  <message>" (not for "run"), "Echo: <text>" (0x00674430)
//   '\b'           remove the last character
//   0x7f           clear the line
//   '\t'           complete the first word (0x00675100, see complete())
//   0x10 / 0x0e    the previous / next history entry (c_GIUp / c_GIDown,
//                  0x00670610); the first step back is the newest entry,
//                  both wrap; any other key ends the walk
//   0x02 / 0x06    a page (8 lines) back / forward through the output
//                  (c_GIPageUp / c_GIPageDown); any other key returns to
//                  the end
//   other          appended while the line is under 128 characters
//
// lines(n) (0x006760e0, slot 0x20) is what the renderer draws (0x1002ba20,
// asked for 20): the last n - 1 output lines (a "+" row under them while
// paged back), then "> " and the line being typed.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace dice::hfe {

class Console;

class ConsoleWindow {
public:
	static constexpr size_t kLineWidth = 128;  // +0xd0: the longest line typed, and the wrap width
	static constexpr size_t kMaxLines = 1024;  // +0x2c
	static constexpr size_t kMaxHistory = 30;  // +0x48
	static constexpr int kPageLines = 8;       // +0xf8
	static constexpr const char* kPrompt = "> "; // +0xdc

	bool open() const { return m_open; }
	void setOpen(bool open) { m_open = open; } // slot 0xa0

	void print(const std::string& text);
	// One typed character; '\r' runs the line on `console`.
	void type(char c, Console& console);
	std::vector<std::string> lines(int count) const;

	const std::string& input() const { return m_input; }
	const std::deque<std::string>& output() const { return m_lines; }

private:
	void run(Console& console);
	// First-word completion over the callable "object.method" names: one
	// match fills it and a space, several their longest common start
	// (ignoring case); Tab again on the unchanged line prints "> line" and
	// the matches.
	void complete(Console& console);

	bool m_open = false;
	std::deque<std::string> m_lines;
	std::deque<std::string> m_history;
	std::string m_input;
	int m_historyIndex = 0; // +0x100
	int m_page = 0;         // +0xfc
	size_t m_completedLength = SIZE_MAX; // +0x2a0: the line's length after the last Tab
	int m_tabs = 0;                      // +0x2a8
};

} // namespace dice::hfe
