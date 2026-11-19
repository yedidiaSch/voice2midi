#pragma once
// ANSI terminal tuner display. Redraws a fixed block in place.
#include <string>

#include "app/engine.hpp"
#include "core/note.hpp"

namespace tone {

class TerminalDisplay {
public:
    TerminalDisplay(const NoteNamer& namer, std::string header);
    ~TerminalDisplay();
    void render(const EngineState& s, unsigned long xruns);

private:
    const NoteNamer& namer_;
    std::string header_;
    bool first_ = true;
};

}  // namespace tone
