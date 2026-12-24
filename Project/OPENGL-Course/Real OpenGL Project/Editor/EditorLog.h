#pragma once

#include <string>
#include <vector>

// What the program says, inside the editor: every line printed to the console window also goes to
// the Console panel and to ramy.log, and short messages can pop up over the scene (toasts).
namespace EditorLog
{
	enum class Level { Info, Success, Warning, Error };

	struct Line {
		Level level;
		std::string text, time;
		int count = 1;	// Said this many times in a row
	};

	// From here on printf / std::cout / stderr are read (the console window still gets them)
	void Capture(const char* logFile);

	void Add(Level level, const std::string& text);
	void Toast(Level level, const std::string& text);	// Added too

	// Warning or error by the words in it
	Level Classify(const std::string& line);

	void RenderConsole(bool* open);
	void RenderToasts();
	int CountErrors();		// Since the console was last looked at
	int CountWarnings();
	Line Last();			// Newest warning or error (empty text: none)
	void Clear();
	std::vector<Line> Lines();
}
