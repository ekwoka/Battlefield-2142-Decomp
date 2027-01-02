#include "Console/ConsoleWindow.h"

#include "Console/Console.h"

#include <algorithm>
#include <cctype>

namespace dice::hfe {

namespace {

bool sameIgnoringCase(char a, char b)
{
	return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
}

} // namespace

void ConsoleWindow::print(const std::string& text)
{
	const auto push = [this](const std::string& line) {
		if (m_lines.size() >= kMaxLines) {
			m_lines.pop_front();
		}
		m_lines.push_back(line);
	};
	std::string line;
	for (const char c : text) {
		if (c == '\n') {
			if (!line.empty()) {
				push(line);
			}
			line.clear();
			continue;
		}
		line += c;
		if (line.size() > kLineWidth) { // 0x00671c20 stores the piece once it passes the width
			push(line);
			line = " ";
		}
	}
	if (!line.empty()) {
		push(line);
	}
}

void ConsoleWindow::type(char c, Console& console)
{
	const bool walk = c == 0x10 || c == 0x0e;
	const bool page = c == 0x02 || c == 0x06;
	if (c == '\r') {
		run(console);
	} else if (c == '\b') {
		if (!m_input.empty()) {
			m_input.pop_back();
		}
	} else if (c == 0x7f) {
		m_input.clear();
	} else if (c == '\t') {
		complete(console);
	} else if (walk) {
		const int count = static_cast<int>(m_history.size());
		if (count != 0) {
			m_historyIndex += c == 0x10 ? -1 : 1;
			if (m_historyIndex < 0) {
				m_historyIndex = count - 1;
			}
			if (m_historyIndex >= count) {
				m_historyIndex = 0;
			}
			m_input = m_history[static_cast<size_t>(m_historyIndex)];
		}
	} else if (page) {
		const int pages = static_cast<int>(m_lines.size()) / kPageLines;
		if (pages != 0) {
			m_page = std::clamp(m_page + (c == 0x02 ? 1 : -1), 0, pages - 1);
		}
	} else if (c != 0 && m_input.size() < kLineWidth) {
		m_input += c;
	}
	if (!walk) {
		m_historyIndex = 0;
	}
	if (!page) {
		m_page = 0;
	}
}

void ConsoleWindow::run(Console& console)
{
	const std::string line = m_input;
	m_input.clear();
	if (!line.empty() && (m_history.empty() || m_history.back() != line)) { // 0x00672070
		if (m_history.size() >= kMaxHistory) {
			m_history.pop_front();
		}
		m_history.push_back(line);
	}
	print(kPrompt + line);
	if (line.empty()) {
		return;
	}
	std::string output;
	switch (console.execute(line, output, ConsoleAccess::User)) {
	case ConsoleResult::Ok:
		print(output);
		break;
	case ConsoleResult::Error: {
		const std::string first = line.substr(0, line.find_first_of(" \t"));
		if (first != "run") {
			print("Error: " + output);
		}
		break;
	}
	case ConsoleResult::Echo:
		print("Echo: " + output);
		break;
	case ConsoleResult::Skipped:
		break;
	}
}

void ConsoleWindow::complete(Console& console)
{
	m_tabs = m_input.size() == m_completedLength ? m_tabs + 1 : 0;
	const size_t space = m_input.find(' ');
	if (space != std::string::npos) {
		// shortcut: the retail second-word completion (0x00675100's first branch, a name map at +0x8c4) is not
		// ported; the line is left as it is.
		m_completedLength = m_input.size();
		return;
	}
	std::vector<std::string> matches;
	for (const std::string& name : console.methodNames(ConsoleAccess::User)) {
		if (name.size() >= m_input.size() && std::equal(m_input.begin(), m_input.end(), name.begin(), sameIgnoringCase)) {
			matches.push_back(name);
		}
	}
	if (m_tabs == 1 && !matches.empty()) {
		print(kPrompt + m_input);
		for (const std::string& name : matches) {
			print(name);
		}
	}
	if (matches.size() == 1) {
		m_input = matches.front() + " ";
	} else if (matches.size() > 1) {
		size_t common = matches.front().size();
		for (const std::string& name : matches) {
			size_t i = 0;
			while (i < common && i < name.size() && sameIgnoringCase(name[i], matches.front()[i])) {
				++i;
			}
			common = i;
		}
		m_input = matches.front().substr(0, std::max(common, m_input.size()));
	}
	m_input.resize(std::min(m_input.size(), kLineWidth));
	m_completedLength = m_input.size();
}

std::vector<std::string> ConsoleWindow::lines(int count) const
{
	const int total = static_cast<int>(m_lines.size());
	int shown = total;
	int start = 0;
	if (count - 1 < total) {
		shown = count - 1;
		start = std::max(total - m_page * kPageLines - shown, 0);
	}
	if (m_page != 0) {
		--shown;
	}
	std::vector<std::string> out;
	for (int i = 0; i < shown && start + i < total; ++i) {
		out.push_back(m_lines[static_cast<size_t>(start + i)]);
	}
	if (m_page != 0) {
		out.emplace_back("++++++++++++++++++++++++++++++++++++++++++++++++++++++++++++");
	}
	out.push_back(kPrompt + m_input);
	return out;
}

} // namespace dice::hfe
