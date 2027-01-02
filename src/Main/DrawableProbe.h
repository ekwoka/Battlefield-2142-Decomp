// A window's next Metal drawable, waited for off the main loop (port addition).
//
// SDL 3's Metal swapchain acquire calls CAMetalLayer nextDrawable, which
// waits up to its 1 s timeout while macOS shows none of the window's frames
// (covered, another Space, starting up, hidden). A host's tick clock then
// drops 20 ticks and its joined players' moves pile up. The probe takes the
// next drawable on a worker thread; the loop draws only once it has one (put
// back unpresented, so SDL's acquire then finds one free), and otherwise
// skips the frame and goes on ticking.
#pragma once

#include <memory>

struct SDL_Window;

namespace dice::hfe {

class DrawableProbe {
public:
	explicit DrawableProbe(SDL_Window* window); // no Metal layer (or not macOS): always ready
	~DrawableProbe();
	// Whether a drawable is free now or within `seconds`. While not, the
	// worker keeps waiting for one: SDL's acquire mustn't be called.
	bool ready(double seconds);

private:
	struct State;
	std::unique_ptr<State> m_state;
};

#ifndef __APPLE__
struct DrawableProbe::State {};
inline DrawableProbe::DrawableProbe(SDL_Window*) {}
inline DrawableProbe::~DrawableProbe() = default;
inline bool DrawableProbe::ready(double) { return true; }
#endif

} // namespace dice::hfe
