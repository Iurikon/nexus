#pragma once
#include <imgui.h>

#include <string>

namespace nexus::app {

// A key for a program that asked for the input records of the Windows console. `character`: what it
// types. Adds nothing on other systems, where no program asks for them.
void add_native_key(std::string& bytes, ImGuiKey key, int character, const ImGuiIO& modifiers);

}
