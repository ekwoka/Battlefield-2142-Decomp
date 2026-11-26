// --log <file> (src/Main/LogFile.h): the parts with no file descriptors.
#include "../src/Main/LogFile.h"
#include "TestMain.h"

using namespace dice::hfe;

TEST(LogFile_StampsTheWallClock)
{
	CHECK(logfile::stamp(0) == "00:00:00.000 ");
	CHECK(logfile::stamp(((14 * 60 + 3) * 60 + 27) * 1000 + 512) == "14:03:27.512 ");
}

TEST(LogFile_CommandLineLeavesSecretsOut)
{
	const char* args[] = {"bf2142", "--game", "source/Battlefield 2142", "--login", "tester:secret@Tester", "+password",
		"hunter2", "--connect", "10.0.0.1:17567", "--login", "--online"};
	const std::string line = logfile::commandLine(11, const_cast<char**>(args));
	CHECK(line.find("secret") == std::string::npos && line.find("hunter2") == std::string::npos);
	CHECK(line.find("--login tester:***@Tester") != std::string::npos);
	CHECK(line.find("+password ***") != std::string::npos);
	CHECK(line.find("\"source/Battlefield 2142\"") != std::string::npos);
	CHECK(line.find("--connect 10.0.0.1:17567 --login --online") != std::string::npos);
}

// Only an option's value is left out, not whatever follows a value that
// mentions a password; a --menu-script that types text is left out whole.
TEST(LogFile_CommandLineLeavesOnlyOptionValuesOut)
{
	const char* args[] = {"bf2142", "--menu-script", "click:login type:hunter2 key:enter", "--screenshot", "shot.png",
		"--name", "password", "--view"};
	const std::string line = logfile::commandLine(8, const_cast<char**>(args));
	CHECK(line.find("hunter2") == std::string::npos);
	CHECK(line.find("--screenshot shot.png --name password --view") != std::string::npos);
}
