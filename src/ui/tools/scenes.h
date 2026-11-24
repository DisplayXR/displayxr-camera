// Canned UI states: the five approved mock-ups (same values) plus the
// "states not drawn" of docs/UI.md. Shared by uipreview and the tests.
#pragma once

#include "camui/camui.h"

#include <string>
#include <vector>

namespace camui {

struct Scene {
	std::string name;  // file stem
	std::string mock;  // docs/ui/ref/<mock>.png reference, "" when none
	std::string bg;    // docs/ui/ref/bg/<bg>.png background
	State state;
};

std::vector<Scene> scenes();
const Scene *find_scene(const std::string &name);

}  // namespace camui
