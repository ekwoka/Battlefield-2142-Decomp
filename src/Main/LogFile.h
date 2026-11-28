// --log <file>: a copy of everything the game prints (stdout and stderr) in
// a file, for playtest reports (not retail: a tool of the rewrite). The
// terminal still shows it all. In the file each line starts with the wall
// clock (HH:MM:SS.mmm), so a note of when something went wrong finds its
// place, and the file is flushed line by line, so it survives a crash but
// for what was still in the pipe.
#pragma once

#include <string>
#include <vector>

namespace dice::hfe::logfile {

// From now on stdout and stderr also go to the file (made anew). `header`
// lines go first (the date is added). False, with a message, if the file
// can't be made.
bool start(const std::string& path, const std::vector<std::string>& header = {});
// Flush, put stdout and stderr back and close the file (also done at exit).
void stop();

// A command line for the header, its secrets left out: the values of
// --login (the password part), +password, --rcon-password and the like.
std::string commandLine(int argc, char** argv);
// "HH:MM:SS.mmm " for a time in milliseconds since local midnight.
std::string stamp(long long millisecondsOfDay);

} // namespace dice::hfe::logfile
